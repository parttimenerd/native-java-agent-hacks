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
 * Category: 🤯 Crazy bat shit (with a legitimate guard-rail angle)
 */

#include <jvmti.h>
#include <jni.h>
#define HP_ALLOW_RAW_SLOT
#include "hotpatch/hotpatch.h"
#include "slots.h"
#include <atomic>
#include <string.h>

struct Thread;
using do_thread_fn_t = void (*)(void* self, Thread* thread);

static hp::AgentContext        g_ctx;
static hp::VtablePatch         g_patch;
static do_thread_fn_t          g_orig   = nullptr;

// JavaThread* (eetop value) of the thread that is immune to suspension.
static std::atomic<uintptr_t> g_immune{0};
static std::atomic<uint64_t>  g_blocked{0};
static std::atomic<uint64_t>  g_forwarded{0};

// ── replacement ──────────────────────────────────────────────────────────────
// Handshake closures run in the target thread's context at a safepoint poll.
// The hot path is a single atomic load + compare for non-immune threads.
static void replacement_do_thread(void* self, Thread* thread) {
    if ((uintptr_t)thread == g_immune.load(std::memory_order_acquire)) {
        uint64_t n = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
        HP_INFO("suspend-immunity: dropped SuspendThreadHandshake #%lu on immune thread %p — thread keeps running",
                (unsigned long)n, (void*)thread);
        return;  // handshake "completes" instantly; thread never suspends
    }
    g_forwarded.fetch_add(1, std::memory_order_relaxed);
    g_orig(self, thread);
}

// ── JNI bridge ───────────────────────────────────────────────────────────────

static void JNICALL n_make_immune(JNIEnv* env, jclass /*cls*/, jthread t) {
    jclass tc = env->GetObjectClass(t);
    jfieldID fid = env->GetFieldID(tc, "eetop", "J");   // sanctioned field-name access
    if (!fid) { HP_ERR("suspend-immunity: eetop field not found"); return; }
    uintptr_t eetop = (uintptr_t)env->GetLongField(t, fid);
    g_immune.store(eetop, std::memory_order_release);
    HP_INFO("suspend-immunity: thread %p is now immune to JVMTI suspension", (void*)eetop);
}

static void JNICALL n_clear_immunity(JNIEnv* /*env*/, jclass /*cls*/) {
    g_immune.store(0, std::memory_order_release);
    HP_INFO("suspend-immunity: immunity cleared");
}

static jint JNICALL n_suspend(JNIEnv* /*env*/, jclass /*cls*/, jthread t) {
    return (jint)g_ctx.jvmti()->SuspendThread(t);
}

static jint JNICALL n_resume(JNIEnv* /*env*/, jclass /*cls*/, jthread t) {
    return (jint)g_ctx.jvmti()->ResumeThread(t);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("makeImmune"),    const_cast<char*>("(Ljava/lang/Thread;)V"), (void*)n_make_immune    },
    { const_cast<char*>("clearImmunity"), const_cast<char*>("()V"),                   (void*)n_clear_immunity },
    { const_cast<char*>("suspendOther"),  const_cast<char*>("(Ljava/lang/Thread;)I"), (void*)n_suspend        },
    { const_cast<char*>("resumeOther"),   const_cast<char*>("(Ljava/lang/Thread;)I"), (void*)n_resume         },
};

// ── agent ────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    g_ctx.init(vm, options, "suspend-immunity");

    jvmtiCapabilities caps{};
    caps.can_suspend = 1;   // required for SuspendThread/ResumeThread
    if (g_ctx.jvmti()->AddCapabilities(&caps) != JVMTI_ERROR_NONE) {
        HP_ERR("suspend-immunity: can_suspend capability refused");
        return JNI_ERR;
    }

    jint rc = g_ctx
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            g_immune.store(0, std::memory_order_release);
            g_patch.revert();
            HP_INFO("suspend-immunity: patch reverted on VMDeath (%lu blocked, %lu forwarded)",
                    (unsigned long)g_blocked.load(), (unsigned long)g_forwarded.load());
        })
        .commit();
    if (rc != JNI_OK) return rc;

    if (!g_patch.apply(hp::slots::SUSPENDTHREAD_DO_THREAD, (void*)replacement_do_thread)) {
        // JDK >= 26 renamed the class (see PORT NOTE in hotpatch/slot_descriptors.h).
        // Defined locally — not in ALL_SLOTS — because it only resolves on JDK >= 26
        // and would break hotpatch's SapMachine-25 verification pass.
        static const hp::VtableSlot SUSPENDTHREAD_CLOSURE_DO_THREAD = {
            "libjvm",
            "__ZTV29SuspendThreadHandshakeClosure",
            0,
            "__ZN29SuspendThreadHandshakeClosure9do_threadEP6Thread",
            "SuspendThreadHandshakeClosure::do_thread(Thread*)"
        };
        HP_INFO("suspend-immunity: SuspendThreadHandshake symbol missing — "
                "trying JDK>=26 SuspendThreadHandshakeClosure");
        if (!g_patch.apply(SUSPENDTHREAD_CLOSURE_DO_THREAD, (void*)replacement_do_thread)) {
            // JDK 28 defines do_thread inline in the class body, so the method
            // symbol itself may not be emitted even though the vtable exists.
            // Last resort: patch expected slot 0 of the >=26 vtable without a
            // method-symbol cross-check.  Slot 0 is do_thread() by definition of
            // the HandshakeClosure layout and matches SapMachine 21/24/25.
            if (hp::find_symbol("libjvm", "__ZTV29SuspendThreadHandshakeClosure")) {
                HP_INFO("suspend-immunity: >=26 vtable found but method symbol inlined away — "
                        "patching slot 0 blindly");
                if (g_patch.apply("libjvm", "__ZTV29SuspendThreadHandshakeClosure",
                                  0, (void*)replacement_do_thread))
                    goto patched;
            }
            HP_ERR("suspend-immunity: vtable patch failed (both <=25 and >=26 symbols)");
            return JNI_ERR;
        }
    }
patched:
    g_orig = (do_thread_fn_t)g_patch.orig_fn;
    HP_INFO("suspend-immunity: SuspendThreadHandshake::do_thread patched — selective immunity active");
    return JNI_OK;
}

