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

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <cstdio>
#include <cstring>

using execute_fn_t = void (*)(void* self, int source, void* thread);

static jvmtiEnv* g_jvmti = nullptr;
static hp::VtablePatch g_start_patch;
static execute_fn_t g_orig_start = nullptr;
static std::atomic<uint64_t> g_blocked_start{0};

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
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
    { const_cast<char*>("blockedStarts"), const_cast<char*>("()J"), (void*)n_blocked_start },
};

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_start_patch.revert();
    HP_INFO("jfr-start-policy-guard: patch reverted on VMDeath (blocked starts=%llu)",
            (unsigned long long)g_blocked_start.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("jfr-start-policy-guard: no JVMTI env");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_start_patch.apply(hp::slots::JFR_START_DCMD_EXECUTE, (void*)replacement_start)) {
        HP_ERR("jfr-start-policy-guard: vtable patch failed");
        on_vm_death(nullptr, nullptr);
        return JNI_ERR;
    }
    g_orig_start = (execute_fn_t)g_start_patch.orig_fn;
    (void)g_orig_start;
    HP_INFO("jfr-start-policy-guard: patched JFR.start execute slot");
    return JNI_OK;
}