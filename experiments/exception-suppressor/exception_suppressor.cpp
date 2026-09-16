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

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <atomic>

struct Thread;
using do_thread_fn_t = void(*)(void* self, Thread* thread);

static hp::VtablePatch  g_patch;
static do_thread_fn_t   g_orig = nullptr;
static std::atomic<int> g_suppressed{0};

// Count of threads we've decided to suppress for (demo: suppress all)
// In a real agent you'd check the thread name or exception type.

static void replacement_do_thread(void* self, Thread* thread) {
    int n = g_suppressed.fetch_add(1) + 1;
    HP_INFO("exception-suppressor: intercepted async exception delivery #%d — SUPPRESSED", n);
    // NOT calling g_orig — exception is silently dropped
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* /*vm*/, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (!g_patch.apply(hp::slots::ASYNC_EXCEPTION_DO_THREAD,
                       (void*)replacement_do_thread)) {
        HP_ERR("exception-suppressor: vtable patch failed");
        return 1;
    }
    g_orig = (do_thread_fn_t)g_patch.orig_fn;

    HP_INFO("exception-suppressor: AsyncExceptionHandshake::do_thread patched at slot 0");
    HP_INFO("exception-suppressor: all async exceptions (ThreadDeath, OOM, JVMTI inject) will be suppressed");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    g_patch.revert();
    HP_INFO("exception-suppressor: %d exception(s) suppressed; patch reverted",
            g_suppressed.load());
}
