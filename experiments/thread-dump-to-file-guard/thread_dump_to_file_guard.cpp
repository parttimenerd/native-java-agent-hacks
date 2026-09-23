/*
 * thread-dump-to-file-guard — refuse `jcmd <pid> Thread.dump_to_file ...`
 *
 * Patches ThreadDumpToFileDCmd::execute(DCmdSource, JavaThread*) (vtable slot
 * 2, verified by descriptor) — the operator-facing command that writes a
 * thread dump to a filesystem path.  The replacement logs the attempt and
 * drops it, preserving the JVM from unexpected disk writes / leakage of stack
 * traces to ad-hoc files.
 *
 * Hot-path discipline: no malloc, no JVM locks, fprintf to stderr only.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🛡️ Good-karma policy guard
 */

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext g_ctx("thread-dump-to-file-guard");
static execute_fn_t g_orig = nullptr;
static std::atomic<uint64_t> g_blocked{0};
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

static void replacement_execute(void* /*self*/, int source, void* /*thread*/) {
    uint64_t seq = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
    fprintf(stderr,
            "[thread-dump-to-file-guard] blocked Thread.dump_to_file seq=%llu source=%s(%d)"
            " — request refused by policy; no dump file written\n",
            (unsigned long long)seq, source_name(source), source);
}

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

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
    HP_INFO("thread-dump-to-file-guard: patch reverted on VMDeath (%llu file dumps refused)",
            (unsigned long long)g_blocked.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& p = g_ctx.patch_vtable<execute_fn_t>(
        THREADDUMP_TO_FILE_DCMD_EXECUTE.lib, THREADDUMP_TO_FILE_DCMD_EXECUTE.vtable_sym,
        THREADDUMP_TO_FILE_DCMD_EXECUTE.method_sym, replacement_execute);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig = p.orig;
    (void)g_orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
