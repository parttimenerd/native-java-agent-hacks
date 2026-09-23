/*
 * exception-suppressor — 🤯 crazy bat shit vtable hack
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
 * Category: 🤯 Crazy bat shit
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "slots.h"

#include <atomic>

struct Thread;
using do_thread_fn_t = void (*)(void* self, Thread* thread);

static hp::AgentContext g_ctx("exception-suppressor");
static do_thread_fn_t g_orig = nullptr;
static std::atomic<int> g_suppressed{0};

// Count of threads we've decided to suppress for (demo: suppress all)
// In a real agent you'd check the thread name or exception type.

static void replacement_do_thread(void* self, Thread* thread) {
    int n = g_suppressed.fetch_add(1) + 1;
    HP_INFO("exception-suppressor: intercepted async exception delivery #%d — SUPPRESSED", n);
    // NOT calling g_orig — exception is silently dropped
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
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

    auto& p = g_ctx.patch_vtable<do_thread_fn_t>(
        ASYNC_EXCEPTION_DO_THREAD.lib, ASYNC_EXCEPTION_DO_THREAD.vtable_sym,
        ASYNC_EXCEPTION_DO_THREAD.method_sym, replacement_do_thread);
    if (!g_ctx.ok()) {
        HP_ERR("exception-suppressor: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    HP_INFO("exception-suppressor: AsyncExceptionHandshake::do_thread patched at slot 0");
    HP_INFO("exception-suppressor: all async exceptions (ThreadDeath, OOM, JVMTI inject) will be "
            "suppressed");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
