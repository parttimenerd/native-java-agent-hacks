/*
 * thread-dump-spy — 🎓 educational vtable hack
 *
 * Patches VM_ThreadDump::doit() (slot 0) — the safepoint-executed method
 * that snapshots every thread's stack, locks, and state into a
 * ThreadDumpResult structure.  This is the exact codepath that runs when
 * you call jstack, jcmd Thread.print, or
 * ManagementFactory.getThreadMXBean().dumpAllThreads().
 *
 * Our replacement calls the original (thread dump proceeds normally),
 * but logs the fact that a thread dump just happened and which thread
 * triggered it.  This demonstrates that the entire thread-snapshot
 * mechanism — across all JDK tooling — funnels through one VM operation
 * and one vtable slot.  An agent that didn't call the original could
 * produce an empty or misleading thread dump.
 *
 * Category: 🎓 Educational
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <atomic>

using doit_fn_t = void(*)(void* self);

static hp::VtablePatch  g_patch;
static doit_fn_t        g_orig = nullptr;
static std::atomic<int> g_count{0};

static void replacement_doit(void* self) {
    int n = g_count.fetch_add(1) + 1;
    HP_INFO("thread-dump-spy: VM_ThreadDump::doit() #%d — thread dump executing at safepoint", n);
    g_orig(self);
    HP_INFO("thread-dump-spy: VM_ThreadDump::doit() #%d — snapshot complete", n);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* /*vm*/, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (!g_patch.apply(hp::slots::VM_THREADDUMP_DOIT,
                       (void*)replacement_doit)) {
        HP_ERR("thread-dump-spy: vtable patch failed");
        return 1;
    }
    g_orig = (doit_fn_t)g_patch.orig_fn;

    HP_INFO("thread-dump-spy: VM_ThreadDump::doit patched at slot 0");
    HP_INFO("thread-dump-spy: jstack, jcmd Thread.print, and ThreadMXBean.dumpAllThreads all monitored");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    g_patch.revert();
    HP_INFO("thread-dump-spy: %d thread dump(s) observed; patch reverted",
            g_count.load());
}
