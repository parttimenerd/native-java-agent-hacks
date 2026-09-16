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

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

using execute_fn_t = void (*)(void* self, int source, void* thread);

static jvmtiEnv*             g_jvmti = nullptr;
static hp::VtablePatch       g_patch;
static execute_fn_t          g_orig = nullptr;
static std::atomic<uint64_t> g_blocked{0};

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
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
    { const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests },
};

static void JNICALL on_class_prepare(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                     jthread /*thread*/, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
        return;
    bool match = strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    g_patch.revert();
    HP_INFO("thread-dump-to-file-guard: patch reverted on VMDeath (%llu file dumps refused)",
            (unsigned long long)g_blocked.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("thread-dump-to-file-guard: no JVMTI env");
        return 1;
    }

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath      = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_patch.apply(hp::slots::THREADDUMP_TO_FILE_DCMD_EXECUTE, (void*)replacement_execute)) {
        HP_ERR("thread-dump-to-file-guard: vtable patch failed");
        return 1;
    }
    g_orig = (execute_fn_t)g_patch.orig_fn;
    (void)g_orig;
    HP_INFO("thread-dump-to-file-guard: ThreadDumpToFileDCmd::execute patched — file dump requests are now no-ops");
    return 0;
}