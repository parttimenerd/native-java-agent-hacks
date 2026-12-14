/*
 * suspend-immunity — selective JVMTI suspend immunity via shared vtable patch
 *
 * Patches SuspendThreadHandshake::do_thread() (slot 0) — the single dispatch
 * point through which EVERY JVMTI SuspendThread request is delivered to a
 * platform thread.  The handshake executes ON the target thread at its next
 * safepoint poll; the stock implementation marks the thread suspended and
 * spins until ResumeThread arrives.
 *
 * Our replacement compares the target against a "protected" JavaThread*
 * (captured from the eetop field of a java.lang.Thread — the one
 * AGENTS.md-sanctioned field-name access) and silently drops the handshake
 * for that one thread: the thread keeps running.  The drop is caller-visible:
 * SuspendThread on the immune thread returns JVMTI_ERROR_THREAD_SUSPENDED
 * (the closure never reported did_suspend()), see README "Limitations".
 *
 * JVM-internal machinery (GC, JFR, attach) never uses this handshake — only
 * JVMTI SuspendThread/SuspendThreadList does — so the VM stays healthy.
 *
 * Class name by JDK (see slots.h):
 *   JDK <= 25   SuspendThreadHandshake::do_thread(Thread*)
 *   JDK 26, 27  SuspendThreadHandshakeClosure::do_thread(Thread*)
 *   JDK 28+     same class, but do_thread is defined inline in the header, so
 *               the method symbol is gone — slot 0 is patched blind.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, Linux x86_64;
 *              OpenJDK 26 aarch64 macOS.
 * Category: Crazy demo — vtable drop with legitimate guard-rail applications
 */

#include <jvmti.h>
#include <jni.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"
#include <atomic>
#include <cstdio>
#include <string>
#include <unistd.h>

struct Thread;
using do_thread_fn_t = void (*)(void* self, Thread* thread);

static jvmtiEnv* g_jvmti = nullptr;
static hp::VtablePatch<do_thread_fn_t> g_patch;

// JavaThread* (eetop value) of the thread that is immune to suspension.
static std::atomic<uintptr_t> g_immune{0};
static std::atomic<uint64_t> g_blocked{0};
static std::atomic<uint64_t> g_forwarded{0};

// ── replacement ──────────────────────────────────────────────────────────────
// Handshake closures run in the target thread's context while the handshake
// machinery holds its per-thread lock, so the hot path must not use stdio
// (rule 8): the drop notice is formatted into a stack buffer and emitted with
// a single write(2).  Non-immune threads pay one atomic load + compare.
static void log_drop(uint64_t n, Thread* thread) {
    if (hp::g_log_level < 1) return;
    char buf[160];
    int len = snprintf(buf, sizeof(buf),
                       "[hotpatch] suspend-immunity: dropped SuspendThreadHandshake #%llu on "
                       "immune thread %p — thread keeps running\n",
                       (unsigned long long)n, (void*)thread);
    if (len <= 0) return;
    if ((size_t)len >= sizeof(buf)) len = (int)sizeof(buf) - 1;
    ssize_t ignored = write(STDERR_FILENO, buf, (size_t)len);
    (void)ignored;
}

static void replacement_do_thread(void* self, Thread* thread) {
    if ((uintptr_t)thread == g_immune.load(std::memory_order_acquire)) {
        log_drop(g_blocked.fetch_add(1, std::memory_order_relaxed) + 1, thread);
        return; // handshake "completes" instantly; thread never suspends
    }
    g_forwarded.fetch_add(1, std::memory_order_relaxed);
    g_patch.orig(self, thread);
}

// ── JNI bridge ───────────────────────────────────────────────────────────────

static uintptr_t eetop_of(JNIEnv* env, jthread t) {
    jclass tc = env->GetObjectClass(t);
    jfieldID fid = env->GetFieldID(tc, "eetop", "J"); // sanctioned field-name access
    if (!fid) {
        HP_ERR("suspend-immunity: eetop field not found");
        return 0;
    }
    return (uintptr_t)env->GetLongField(t, fid);
}

static void JNICALL n_make_immune(JNIEnv* env, jclass /*cls*/, jthread t) {
    uintptr_t eetop = eetop_of(env, t);
    if (!eetop) return;
    g_immune.store(eetop, std::memory_order_release);
    HP_INFO("suspend-immunity: thread %p is now immune to JVMTI suspension", (void*)eetop);
}

static void JNICALL n_clear_immunity(JNIEnv* /*env*/, jclass /*cls*/) {
    g_immune.store(0, std::memory_order_release);
    HP_INFO("suspend-immunity: immunity cleared");
}

// Demo-only helpers so Demo.java can drive JVMTI suspend/resume itself.
static jint JNICALL n_suspend(JNIEnv* /*env*/, jclass /*cls*/, jthread t) {
    return (jint)g_jvmti->SuspendThread(t);
}

static jint JNICALL n_resume(JNIEnv* /*env*/, jclass /*cls*/, jthread t) {
    return (jint)g_jvmti->ResumeThread(t);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("makeImmune"), const_cast<char*>("(Ljava/lang/Thread;)V"),
     (void*)n_make_immune},
    {const_cast<char*>("clearImmunity"), const_cast<char*>("()V"), (void*)n_clear_immunity},
    {const_cast<char*>("suspendOther"), const_cast<char*>("(Ljava/lang/Thread;)I"),
     (void*)n_suspend},
    {const_cast<char*>("resumeOther"), const_cast<char*>("(Ljava/lang/Thread;)I"), (void*)n_resume},
};

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

// JVMTI ThreadEnd fires on the dying thread, while its JavaThread is still
// alive and before the CHeap JavaThread* becomes reusable.  If that JavaThread*
// is our immune target, drop the stored pointer now: otherwise g_immune goes
// stale and a later thread whose JavaThread recycles the freed address would
// be spuriously immune (observed in testing: ~0.4-0.5% of churned threads).
static void JNICALL cb_thread_end(jvmtiEnv*, JNIEnv* jni, jthread thread) {
    uintptr_t cur = g_immune.load(std::memory_order_acquire);
    if (cur && eetop_of(jni, thread) == cur) {
        g_immune.store(0, std::memory_order_release);
        HP_INFO("suspend-immunity: immune thread %p died — immunity cleared", (void*)cur);
    }
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_immune.store(0, std::memory_order_release);
    g_patch.revert();
    HP_INFO("suspend-immunity: patch reverted on VMDeath (%lu blocked, %lu forwarded)",
            (unsigned long)g_blocked.load(), (unsigned long)g_forwarded.load());
}

// Last-resort fallback for JDK >= 28, where do_thread is defined inline and its
// method symbol is gone, so find_vtable_slot cannot verify the slot.  Patches
// slot 0 (the only virtual a HandshakeClosure subclass overrides) and fills
// in the VtablePatch fields by hand so the normal revert() path undoes it.
static bool patch_slot0_blind(const char* lib, const char* vtable_sym) {
    void* vtable = hp::find_symbol(lib, vtable_sym);
    if (!vtable) return false;
    void** base = (void**)vtable + 2;
    if (*base == (void*)replacement_do_thread) return false; // already patched (double load)
    if (!hp::make_writable(base, sizeof(void*))) return false;
    g_patch.orig = (do_thread_fn_t)*base;
    g_patch.slot_ptr = base;
    g_patch.slot_ptr_saved_ = base;
    g_patch.repl_ = replacement_do_thread;
    hp::detail::atomic_store_ptr(base, (void*)replacement_do_thread);
#ifdef __APPLE__
    hp::restore_protection(base, sizeof(void*), VM_PROT_READ | VM_PROT_EXECUTE);
#else
    hp::restore_protection(base, sizeof(void*), PROT_READ | PROT_EXEC);
#endif
    HP_INFO("suspend-immunity: patched slot 0 of %s blindly", vtable_sym);
    return true;
}

// ── agent ────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    jvmtiCapabilities caps{};
    caps.can_suspend = 1; // required for SuspendThread/ResumeThread
    if (!hp::add_capabilities(g_jvmti, "suspend-immunity", &caps)) return JNI_ERR;

    // Pick the class name the running libjvm actually has (quiet probe, so
    // the version we are not on does not spam ERR lines), then patch.
    const std::string v2_vtable = hp::make_vtable_sym(SUSPEND_DO_THREAD_V2.class_name);
    const bool have_v2 = hp::find_symbol_quiet("libjvm", v2_vtable.c_str()) != nullptr;
    bool patched =
        g_patch._init(have_v2 ? SUSPEND_DO_THREAD_V2 : SUSPEND_DO_THREAD, replacement_do_thread);
    if (!patched && have_v2) {
        HP_INFO("suspend-immunity: %s present but do_thread symbol missing (JDK >= 28 inlines "
                "it) — patching slot 0 blindly",
                v2_vtable.c_str());
        patched = patch_slot0_blind("libjvm", v2_vtable.c_str());
    }
    if (!patched) {
        HP_ERR("suspend-immunity: vtable patch failed (%s::do_thread)",
               have_v2 ? SUSPEND_DO_THREAD_V2.class_name : SUSPEND_DO_THREAD.class_name);
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    cbs.ThreadEnd = cb_thread_end;
    if (!hp::setup_events(
            g_jvmti, "suspend-immunity", cbs,
            {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_THREAD_END})) {
        g_patch.revert(); // no VMDeath callback will ever run to undo it
        return JNI_ERR;
    }

    HP_INFO(
        "suspend-immunity: SuspendThreadHandshake::do_thread patched — selective immunity active");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
