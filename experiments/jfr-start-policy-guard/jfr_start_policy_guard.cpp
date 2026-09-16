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
#include "slots.h"

using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext      g_ctx;
static execute_fn_t          g_orig_start = nullptr;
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

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    jint rc = g_ctx.init(vm, options, "jfr-start-policy-guard")
        .patch<execute_fn_t>(hp::slots::JFR_START_DCMD_EXECUTE, replacement_start)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("jfr-start-policy-guard: patch reverted on VMDeath (blocked starts=%llu)",
                    (unsigned long long)g_blocked_start.load(std::memory_order_relaxed));
        })
        .commit();
    if (rc == JNI_OK) g_orig_start = (execute_fn_t)g_ctx.patches_[0].orig_fn;
    (void)g_orig_start;
    return rc;
}
