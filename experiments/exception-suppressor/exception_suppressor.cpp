/*
 * exception-suppressor — vtable patch on AsyncExceptionHandshake
 *
 * Patches AsyncExceptionHandshake::do_thread() (slot 0) — the method
 * the JVM calls to deliver asynchronous exceptions to a thread.
 * Async exceptions include: ThreadDeath (Thread.stop()), OutOfMemoryError
 * delivered during GC, and exceptions injected via JVMTI AsyncException.
 *
 * Our replacement logs the delivery attempt and silently drops it.
 * The target thread never sees the exception.  This demonstrates that
 * the async exception delivery mechanism is a single vtable call, and
 * that any agent with this patch can make threads immune to Thread.stop(),
 * OOM injection, and JVMTI-injected exceptions.
 *
 * WARNING: suppressing OOM exceptions means threads running out of memory
 * will hang instead of crashing.  Suppressing ThreadDeath makes threads
 * un-stoppable.  This is intentionally dangerous — for educational purposes.
 *
 * Category: Dangerous demo
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <atomic>

struct Thread;
using do_thread_fn_t = void (*)(void* self, Thread* thread);

static hp::AgentContext g_ctx("exception-suppressor");
static do_thread_fn_t g_orig = nullptr;
static std::atomic<int> g_suppressed{0};

// JDK 26+ renamed AsyncExceptionHandshake → AsyncExceptionHandshakeClosure
HP_MANGLE(k_async_v2_vtable, "__ZTV30AsyncExceptionHandshakeClosure"); // vtable, JDK 26+

// Count of threads we've decided to suppress for (demo: suppress all)
// In a real agent you'd check the thread name or exception type.

static void replacement_do_thread(void* /*self*/, Thread* /*thread*/) {
    // Runs inside a handshake on an arbitrary Java thread — no logging,
    // no JVMTI, just the atomic bump (AGENTS.md rule 8).
    g_suppressed.fetch_add(1);
    // NOT calling g_orig — exception is silently dropped
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_ctx.shutdown(); // revert + disarm static-dtor path
    HP_INFO("exception-suppressor: %d exception(s) suppressed; patch reverted",
            g_suppressed.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("exception-suppressor: GetEnv failed");
        return JNI_ERR;
    }

    // JDK 25: AsyncExceptionHandshake::do_thread
    // JDK 26: AsyncExceptionHandshakeClosure::do_thread (class renamed)
    // Try JDK 26+ name first (probe via symbol query), fall back to ≤25 form.
    const bool have_v2 = hp::find_symbol_quiet("libjvm", k_async_v2_vtable) != nullptr;
    const hp::SlotSpec& slot = have_v2 ? ASYNC_EXCEPTION_DO_THREAD_V2 : ASYNC_EXCEPTION_DO_THREAD;
    auto& p = g_ctx.patch_vtable(slot, (do_thread_fn_t)replacement_do_thread);
    if (!g_ctx.ok()) {
        HP_ERR("exception-suppressor: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = p.orig;
    (void)g_orig; // never forwarded — the exception is dropped by design

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "exception-suppressor", cbs, {JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    HP_INFO("exception-suppressor: AsyncExceptionHandshake::do_thread patched (runtime-resolved)");
    HP_INFO("exception-suppressor: all async exceptions (ThreadDeath, OOM, JVMTI inject) will be "
            "suppressed");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
