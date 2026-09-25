/*
 * system-gc-guard — refuse explicit GC requests (`jcmd <pid> GC.run`)
 *
 * Patches SystemGCDCmd::execute(DCmdSource, JavaThread*) (vtable slot 2,
 * verified) — the diagnostic command behind `jcmd GC.run`.  The
 * replacement logs the attempt (request source: AttachAPI / MBean /
 * internal) and DROPS it, returning to the caller as if nothing happened
 * from the JVM's perspective.  The jcmd reply is empty either way.
 *
 * Why this slot: System.gc() from Java code goes through
 * java_lang_System::static_in_libraries → Runtime.gc native →
 * Universe::heap()->collect directly and never touches the dcmd — this is
 * specifically a perimeter guard against OPERATOR-triggered explicit GCs
 * via the attach/mbean surface (the classic "someone ran jcmd GC.run to
 * 'fix' memory pressure and froze the app" incident).
 *
 * The blocked-request counter is exposed through registerNatives on the
 * Demo class — the same bridge a real deployment would wire to metrics.
 *
 * Hot-path discipline: no malloc, no JVM locks, fprintf to stderr only.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🛡️ Good-karma reliability guard
 */

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

// void SystemGCDCmd::execute(DCmdSource, JavaThread*)
using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext g_ctx("system-gc-guard");
static std::atomic<uint64_t> g_blocked{0};
static std::atomic<bool> g_cleanup_done{false};
static jvmtiEnv* g_jvmti = nullptr;

static const char* source_name(int s) {
    switch (s) {
    case 1:
        return "Internal";
    case 2:
        return "AttachAPI";
    case 4:
        return "MBean";
    default:
        return "Unknown";
    }
}

// ── replacement: log + drop, never forward ───────────────────────────────────

static void replacement_execute(void* /*self*/, int source, void* /*thread*/) {
    uint64_t seq = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
    fprintf(stderr,
            "[system-gc-guard] blocked explicit GC seq=%llu source=%s(%d)"
            " — requests via jcmd/MXBean GC.run are refused by policy\n",
            (unsigned long long)seq, source_name(source), source);
}

// ── native bridge (Demo.<natives>) ───────────────────────────────────────────

static jlong JNICALL n_blocked_requests(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_blocked.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests},
};

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void cleanup_agent(const char* reason) {
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;

    g_ctx.revert_all();
    HP_INFO("system-gc-guard: patch reverted on %s (%llu GC requests refused)", reason,
            (unsigned long long)g_blocked.load(std::memory_order_relaxed));
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup_agent("VMDeath");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    g_blocked.store(0, std::memory_order_relaxed);
    g_cleanup_done.store(false, std::memory_order_relaxed);
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    g_ctx.patch_vtable<execute_fn_t>(SYSTEMGC_DCMD_EXECUTE, replacement_execute);
    if (!g_ctx.ok()) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup_agent("Agent_OnUnload");
}
