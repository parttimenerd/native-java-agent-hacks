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
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <atomic>
#include <cstdio>
#include <unistd.h>

using doit_fn_t = void (*)(void* self);

static hp::AgentContext g_ctx("thread-dump-spy");
static doit_fn_t g_orig = nullptr;
static std::atomic<int> g_count{0};

// Lock-free reporting: doit() runs on the VM thread *at a safepoint* — a
// stopped Java thread may hold the stdio lock, so fprintf() here can
// deadlock the VM.  snprintf into a stack buffer + bare write() owns no
// locks (same idiom as safepoint-logger).
static void spy_note(int n, const char* phase) {
    char buf[160];
    int len =
        std::snprintf(buf, sizeof(buf),
                      "thread-dump-spy: VM_ThreadDump::doit() #%d — thread dump %s\n", n, phase);
    if (len > 0)
        write(STDERR_FILENO, buf, (size_t)len < sizeof(buf) ? (size_t)len : sizeof(buf) - 1);
}

static void replacement_doit(void* self) {
    int n = g_count.fetch_add(1) + 1;
    spy_note(n, "executing at safepoint");
    g_orig(self);
    spy_note(n, "snapshot complete");
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_ctx.shutdown(); // revert + disarm static-dtor path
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
    if (!hp::setup_events(jvmti, "thread-dump-spy", cbs, {JVMTI_EVENT_VM_DEATH})) return JNI_ERR;

    HP_INFO("thread-dump-spy: VM_ThreadDump::doit patched at slot %d", slot);
    HP_INFO("thread-dump-spy: jstack, jcmd Thread.print, and ThreadMXBean.dumpAllThreads all "
            "monitored");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
