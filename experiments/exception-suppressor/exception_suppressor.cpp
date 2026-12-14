/*
 * exception-suppressor — vtable patch on AsyncExceptionHandshake
 *
 * Patches AsyncExceptionHandshake::do_thread() (slot 0; renamed
 * AsyncExceptionHandshakeClosure in JDK 26) — the method the JVM runs on the
 * target thread to deliver an asynchronous exception.  On JDK 21+ the only
 * producer left is JVMTI StopThread (Thread.stop() throws
 * UnsupportedOperationException since JDK 20), which is what debuggers use
 * to "throw exception in thread".
 *
 * Our replacement counts the delivery and does NOT call the original: the
 * exception is silently dropped and the target thread never sees it.  The
 * companion injector agent (injector.cpp) fires five StopThread exceptions at
 * the demo's "victim" thread to prove it.
 *
 * WARNING: this makes threads immune to JVMTI-injected exceptions — the
 * debugger's request is acknowledged but has no effect.  Educational only.
 *
 * Category: Dangerous demo
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <atomic>
#include <string>

struct Thread;
using do_thread_fn_t = void (*)(void* self, Thread* thread);

static hp::AgentContext g_ctx("exception-suppressor");
static std::atomic<int> g_suppressed{0};

// Runs inside a handshake on the target thread — no logging, no JVMTI, just
// the atomic bump (AGENTS.md rule 8).  The original is never called, so the
// exception is dropped.  (A selective agent would filter on thread/exception.)
static void replacement_do_thread(void* /*self*/, Thread* /*thread*/) {
    g_suppressed.fetch_add(1);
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

    // Probe (quietly) which class name this libjvm has, then patch that one.
    const std::string v2_vtable = hp::make_vtable_sym(ASYNC_EXCEPTION_DO_THREAD_V2.class_name);
    const bool have_v2 = hp::find_symbol_quiet("libjvm", v2_vtable.c_str()) != nullptr;
    const hp::SlotSpec& slot = have_v2 ? ASYNC_EXCEPTION_DO_THREAD_V2 : ASYNC_EXCEPTION_DO_THREAD;
    g_ctx.patch_vtable(slot, (do_thread_fn_t)replacement_do_thread);
    if (!g_ctx.ok()) {
        HP_ERR("exception-suppressor: vtable patch failed (%s::do_thread)", slot.class_name);
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "exception-suppressor", cbs, {JVMTI_EVENT_VM_DEATH})) {
        g_ctx.shutdown(); // no VMDeath callback will ever run to undo it
        return JNI_ERR;
    }

    HP_INFO("exception-suppressor: AsyncExceptionHandshake::do_thread patched (runtime-resolved)");
    HP_INFO("exception-suppressor: all async exceptions (JVMTI StopThread) will be suppressed");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
