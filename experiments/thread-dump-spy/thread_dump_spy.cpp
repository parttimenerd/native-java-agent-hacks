/*
 * thread-dump-spy — 🎓 educational vtable hack
 *
 * Patches doit() on the three concrete safepoint op classes that carry out
 * thread dumps on modern JDKs:
 *
 *   VM_ThreadDump     — ThreadMXBean.dumpAllThreads (management path)
 *   VM_PrintThreads   — jcmd Thread.print / jstack / SIGQUIT text dump
 *   VM_FindDeadlocks  — deadlock scan appended by Thread.print -l / ThreadMXBean
 *
 * Patching only VM_ThreadDump (as this agent used to) is silently inert for
 * jcmd/jstack on JDK ≥ 24: ThreadDumpDCmd executes VM_PrintThreads +
 * VM_FindDeadlocks instead, each dispatched through its own concrete vtable.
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
static std::atomic<int> g_count{0};

// Lock-free reporting: doit() runs on the VM thread *at a safepoint* — a
// stopped Java thread may hold the stdio lock, so fprintf() here can
// deadlock the VM.  snprintf into a stack buffer + bare write() owns no
// locks (same idiom as safepoint-logger).
static void spy_note(int n, const char* cls, const char* phase) {
    char buf[160];
    int len =
        std::snprintf(buf, sizeof(buf), "thread-dump-spy: %s::doit() #%d — %s\n", cls, n, phase);
    if (len > 0)
        write(STDERR_FILENO, buf, (size_t)len < sizeof(buf) ? (size_t)len : sizeof(buf) - 1);
}

// One hook per concrete op class: a shared hook cannot know which original
// to forward to.
static doit_fn_t g_orig_thread_dump = nullptr;
static doit_fn_t g_orig_print_threads = nullptr;
static doit_fn_t g_orig_find_deadlocks = nullptr;

#define HP_SPY_HOOK(NAME, ORIG, CLS)                                                               \
    static void NAME(void* self) {                                                                 \
        int n = g_count.fetch_add(1) + 1;                                                          \
        spy_note(n, CLS, "executing at safepoint");                                                \
        if (ORIG) ORIG(self);                                                                      \
        spy_note(n, CLS, "snapshot complete");                                                     \
    }

HP_SPY_HOOK(repl_thread_dump, g_orig_thread_dump, "VM_ThreadDump")
HP_SPY_HOOK(repl_print_threads, g_orig_print_threads, "VM_PrintThreads")
HP_SPY_HOOK(repl_find_deadlocks, g_orig_find_deadlocks, "VM_FindDeadlocks")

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

    auto& p1 = g_ctx.patch_vtable<doit_fn_t>(VM_THREADDUMP_DOIT, repl_thread_dump);
    if (p1.is_active()) g_orig_thread_dump = p1.orig;
    auto& p2 = g_ctx.patch_vtable<doit_fn_t>(VM_PRINTTHREADS_DOIT, repl_print_threads);
    if (p2.is_active()) g_orig_print_threads = p2.orig;
    auto& p3 = g_ctx.patch_vtable<doit_fn_t>(VM_FINDDEADLOCKS_DOIT, repl_find_deadlocks);
    if (p3.is_active()) g_orig_find_deadlocks = p3.orig;
    int patched = (p1.is_active() ? 1 : 0) + (p2.is_active() ? 1 : 0) + (p3.is_active() ? 1 : 0);
    if (patched == 0) {
        HP_ERR("thread-dump-spy: no dump op vtable could be patched");
        g_ctx.shutdown(); // nothing should stay partially armed
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "thread-dump-spy", cbs, {JVMTI_EVENT_VM_DEATH})) return JNI_ERR;

    HP_INFO("thread-dump-spy: patched doit() on %d concrete op classes "
            "(VM_ThreadDump %s, VM_PrintThreads %s, VM_FindDeadlocks %s)",
            patched, p1.is_active() ? "✓" : "✗", p2.is_active() ? "✓" : "✗",
            p3.is_active() ? "✓" : "✗");
    HP_INFO("thread-dump-spy: jstack, jcmd Thread.print, and ThreadMXBean.dumpAllThreads all "
            "monitored");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
