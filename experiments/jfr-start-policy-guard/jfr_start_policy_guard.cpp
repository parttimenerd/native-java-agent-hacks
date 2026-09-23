/*
 * jfr-start-policy-guard — refuse operator-triggered JFR.start commands
 *
 * Patches the JFR.start DCmd execute slot and drops requests by policy. This is
 * a conservative first guardrail: if operators are not allowed to create
 * recordings dynamically, deny that entry point while leaving unrelated JVM
 * activity untouched.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🛡️ Good-karma policy guard
 */

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext g_ctx("jfr-start-policy-guard");
static execute_fn_t g_orig_start = nullptr;
static std::atomic<uint64_t> g_blocked_start{0};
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

static void replacement_start(void*, int source, void*) {
    uint64_t seq = g_blocked_start.fetch_add(1, std::memory_order_relaxed) + 1;
    std::fprintf(stderr,
                 "[jfr-start-policy-guard] blocked JFR.start seq=%llu source=%s(%d)"
                 " — policy forbids starting recordings dynamically\n",
                 (unsigned long long)seq, source_name(source), source);
}

static jlong JNICALL n_blocked_start(JNIEnv*, jclass) {
    return (jlong)g_blocked_start.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("blockedStarts"), const_cast<char*>("()J"), (void*)n_blocked_start},
};

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
    HP_INFO("jfr-start-policy-guard: patch reverted on VMDeath (blocked starts=%llu)",
            (unsigned long long)g_blocked_start.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& p = g_ctx.patch_vtable<execute_fn_t>(
        JFR_START_DCMD_EXECUTE.lib, JFR_START_DCMD_EXECUTE.vtable_sym,
        JFR_START_DCMD_EXECUTE.method_sym, replacement_start);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_start = p.orig;
    (void)g_orig_start;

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
