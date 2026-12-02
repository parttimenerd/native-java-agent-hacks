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
 * for that one thread: JVMTI SuspendThread returns JVMTI_ERROR_NONE, the
 * caller believes the thread is suspended, but the thread keeps running.
 *
 * JVM-internal machinery (GC, JFR, attach) never uses this handshake — only
 * JVMTI SuspendThread/SuspendThreadList does — so the VM stays healthy.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: Crazy demo — vtable drop with legitimate guard-rail applications
 */

#include <jvmti.h>
#include <jni.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"
#include <atomic>
#include <string.h>

struct Thread;
using do_thread_fn_t = void (*)(void* self, Thread* thread);

static jvmtiEnv* g_jvmti = nullptr;
static hp::VtablePatch<do_thread_fn_t> g_patch;
static do_thread_fn_t g_orig = nullptr;

// JavaThread* (eetop value) of the thread that is immune to suspension.
static std::atomic<uintptr_t> g_immune{0};
static std::atomic<uint64_t> g_blocked{0};
static std::atomic<uint64_t> g_forwarded{0};

// ── replacement ──────────────────────────────────────────────────────────────
// Handshake closures run in the target thread's context at a safepoint poll.
// The hot path is a single atomic load + compare for non-immune threads.
static void replacement_do_thread(void* self, Thread* thread) {
    if ((uintptr_t)thread == g_immune.load(std::memory_order_acquire)) {
        uint64_t n = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
        HP_INFO("suspend-immunity: dropped SuspendThreadHandshake #%lu on immune thread %p — "
                "thread keeps running",
                (unsigned long)n, (void*)thread);
        return; // handshake "completes" instantly; thread never suspends
    }
    g_forwarded.fetch_add(1, std::memory_order_relaxed);
    g_orig(self, thread);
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

// Try to patch slot 0 of a vtable blindly (method symbol may be inlined away).
// Used as last-resort fallback on JDK >= 28.
static bool patch_slot0_blind(const char* lib, const char* vtable_sym) {
    void* vtable = hp::find_symbol(lib, vtable_sym);
    if (!vtable) return false;
    void** base = (void**)vtable + 2;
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
    if (g_jvmti->AddCapabilities(&caps) != JVMTI_ERROR_NONE) {
        HP_ERR("suspend-immunity: can_suspend capability refused");
        return JNI_ERR;
    }

    // SuspendThreadHandshake::do_thread(Thread*) — single overload,
    // Thread* arg verified against libjvm symbols (see slots.h).
    bool patched = g_patch._init(SUSPENDTHREAD_DO_THREAD, replacement_do_thread);

    if (!patched) {
        // JDK >= 26 renamed the class.
        HP_INFO("suspend-immunity: SuspendThreadHandshake symbol missing — "
                "trying JDK>=26 SuspendThreadHandshakeClosure");
        patched = g_patch._init(HP_SLOT_ARGS(SuspendThreadHandshakeClosure, do_thread, Thread*),
                                replacement_do_thread);

        if (!patched) {
            // JDK 28 defines do_thread inline; method symbol may be absent.
            // Last resort: patch slot 0 of the >=26 vtable blindly.
            std::string vtable_sym = hp::make_vtable_sym("SuspendThreadHandshakeClosure");
            if (hp::find_symbol_quiet("libjvm", vtable_sym.c_str())) {
                HP_INFO("suspend-immunity: >=26 vtable found but method symbol inlined away — "
                        "patching slot 0 blindly");
                patched = patch_slot0_blind("libjvm", vtable_sym.c_str());
            }
        }
    }

    if (!patched) {
        HP_ERR("suspend-immunity: vtable patch failed (both <=25 and >=26 symbols)");
        return JNI_ERR;
    }
    g_orig = g_patch.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    cbs.ThreadEnd = cb_thread_end;
    if (!hp::setup_events(
            g_jvmti, "suspend-immunity", cbs,
            {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_THREAD_END}))
        return JNI_ERR;

    HP_INFO(
        "suspend-immunity: SuspendThreadHandshake::do_thread patched — selective immunity active");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
