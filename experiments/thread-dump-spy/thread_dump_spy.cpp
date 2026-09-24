/*
 * thread-dump-spy — 🎓 educational vtable hack
 *
 * Patches VM_ThreadDump::doit() (slot 0) — the safepoint-executed method
 * that snapshots every thread's stack, locks, and state into a
 * ThreadDumpResult structure.
 *
 * Category: 🎓 Educational
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "slots.h"

#include <atomic>

using doit_fn_t = void (*)(void* self);

static hp::AgentContext g_ctx("thread-dump-spy");
static doit_fn_t g_orig = nullptr;
static std::atomic<int> g_count{0};

static void replacement_doit(void* self) {
    int n = g_count.fetch_add(1) + 1;
    HP_INFO("thread-dump-spy: VM_ThreadDump::doit() #%d — thread dump executing at safepoint", n);
    g_orig(self);
    HP_INFO("thread-dump-spy: VM_ThreadDump::doit() #%d — snapshot complete", n);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
    HP_INFO("thread-dump-spy: %d thread dump(s) observed; patch reverted", g_count.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("thread-dump-spy: GetEnv failed");
        return JNI_ERR;
    }

    int slot = hp::find_vtable_slot(VM_THREADDUMP_DOIT);
    if (slot < 0) {
        HP_ERR("thread-dump-spy: slot resolution failed");
        return JNI_ERR;
    }
    auto& p = g_ctx.patch_vtable<doit_fn_t>(VM_THREADDUMP_DOIT, replacement_doit);
    if (!g_ctx.ok()) {
        HP_ERR("thread-dump-spy: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    HP_INFO("thread-dump-spy: VM_ThreadDump::doit patched at slot %d", slot);
    HP_INFO("thread-dump-spy: jstack, jcmd Thread.print, and ThreadMXBean.dumpAllThreads all "
            "monitored");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
