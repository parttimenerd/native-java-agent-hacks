/*
 * clock-skew: multiplies elapsed time reported by System.currentTimeMillis()
 * and System.nanoTime() by a configurable factor.
 *
 * Technique: JVMTI NativeMethodBind — intercepts the first binding of the
 * native implementations of java.lang.System.currentTimeMillis and
 * java.lang.System.nanoTime, replacing the function pointer before it is
 * committed.  No __TEXT patching needed; works on Apple Silicon with SIP.
 *
 * Agent option: multiplier as a double, e.g. -agentpath:libclock_skew.dylib=2.0
 * Default multiplier: 1.0 (no-op).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <atomic>
#include <stdint.h>

static double            g_multiplier = 1.0;
static uint64_t          g_anchor_ns  = 0;
static std::atomic<bool> g_active{false};

// ─────────────────────────────────────────────────────────────────────────────
// Time helpers
// ─────────────────────────────────────────────────────────────────────────────

static uint64_t real_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t skew_ns() {
    uint64_t now     = real_ns();
    uint64_t elapsed = now - g_anchor_ns;
    return g_anchor_ns + (uint64_t)(elapsed * g_multiplier);
}

// ─────────────────────────────────────────────────────────────────────────────
// Replacement native implementations
// ─────────────────────────────────────────────────────────────────────────────

// Signature of JVM_CurrentTimeMillis: (JNIEnv*, jclass) → jlong
static jlong JNICALL replacement_currentTimeMillis(JNIEnv*, jclass) {
    return (jlong)(skew_ns() / 1000000ULL);
}

// Signature of JVM_NanoTime: (JNIEnv*, jclass) → jlong
static jlong JNICALL replacement_nanoTime(JNIEnv*, jclass) {
    return (jlong)skew_ns();
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI callbacks
// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL on_native_method_bind(jvmtiEnv* jvmti, JNIEnv*,
                                           jthread, jmethodID method,
                                           void* address, void** new_address) {
    if (!g_active.load(std::memory_order_acquire)) return;

    char* name  = nullptr;
    char* klass = nullptr;
    jvmtiError err;
    err = jvmti->GetMethodName(method, &name, nullptr, nullptr);
    if (err != JVMTI_ERROR_NONE || !name) return;

    jclass declaring = nullptr;
    err = jvmti->GetMethodDeclaringClass(method, &declaring);
    if (err == JVMTI_ERROR_NONE && declaring) {
        jvmti->GetClassSignature(declaring, &klass, nullptr);
    }

    bool is_system = (klass && strcmp(klass, "Ljava/lang/System;") == 0);

    if (is_system && strcmp(name, "currentTimeMillis") == 0) {
        HP_INFO("clock-skew: binding currentTimeMillis %p → replacement", address);
        *new_address = (void*)replacement_currentTimeMillis;
    } else if (is_system && strcmp(name, "nanoTime") == 0) {
        HP_INFO("clock-skew: binding nanoTime %p → replacement", address);
        *new_address = (void*)replacement_nanoTime;
    }

    if (name)  jvmti->Deallocate((unsigned char*)name);
    if (klass) jvmti->Deallocate((unsigned char*)klass);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    g_anchor_ns = real_ns();
    g_active.store(true, std::memory_order_release);
    HP_INFO("clock-skew: active (multiplier=%.3f)", g_multiplier);
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_active.store(false, std::memory_order_release);
    HP_INFO("clock-skew: agent unloaded");
}

// ─────────────────────────────────────────────────────────────────────────────
// Agent entry point
// ─────────────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    if (options && *options &&
        !strstr(options, "quiet") && !strstr(options, "verbose")) {
        double m = atof(options);
        if (m != 0.0) g_multiplier = m;
    }
    HP_INFO("clock-skew: multiplier=%.3f", g_multiplier);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("clock-skew: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    jvmtiCapabilities caps{};
    caps.can_generate_native_method_bind_events = 1;
    if (jvmti->AddCapabilities(&caps) != JVMTI_ERROR_NONE) {
        HP_ERR("clock-skew: AddCapabilities(NativeMethodBind) failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit            = on_vm_init;
    cbs.VMDeath           = on_vm_death;
    cbs.NativeMethodBind  = on_native_method_bind;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,             nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH,            nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_NATIVE_METHOD_BIND,  nullptr);
    return JNI_OK;
}
