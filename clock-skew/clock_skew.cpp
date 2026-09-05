/*
 * clock-skew: patches os::javaTimeMillis() and os::javaTimeNanos() in libjvm
 * to multiply elapsed time by a configurable factor.
 *
 * Technique: hp::InlinePatch — 16-byte trampoline into libjvm __TEXT.
 *
 * Agent option: multiplier as a double, e.g. -agentpath:libclock_skew.dylib=2.0
 * Default multiplier: 1.0 (no-op).
 *
 * Symbol names (SapMachine 25 aarch64):
 *   __ZN2os14javaTimeMillisEv   (os::javaTimeMillis())
 *   __ZN2os13javaTimeNanosEv    (os::javaTimeNanos())
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <atomic>
#include <stdint.h>

static double            g_multiplier = 1.0;
static uint64_t          g_anchor_ns  = 0;
static std::atomic<bool> g_patched{false};

static hp::InlinePatch g_patch_millis;
static hp::InlinePatch g_patch_nanos;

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

static __attribute__((noinline)) int64_t replacement_millis() {
    return (int64_t)(skew_ns() / 1000000ULL);
}

static __attribute__((noinline)) int64_t replacement_nanos() {
    return (int64_t)skew_ns();
}

// ─────────────────────────────────────────────────────────────────────────────
// Apply / revert
// ─────────────────────────────────────────────────────────────────────────────

static bool patch_all() {
    bool ok = true;
    ok &= g_patch_millis.apply("libjvm", "__ZN2os14javaTimeMillisEv",
                               (void*)replacement_millis);
    ok &= g_patch_nanos.apply("libjvm", "__ZN2os13javaTimeNanosEv",
                              (void*)replacement_nanos);
    if (ok) {
        g_patched = true;
        HP_INFO("clock-skew: patched javaTimeMillis + javaTimeNanos (multiplier=%.3f)",
                g_multiplier);
    }
    return ok;
}

static void revert_all() {
    if (!g_patched.exchange(false)) return;
    g_patch_millis.revert();
    g_patch_nanos.revert();
    HP_INFO("clock-skew: patches reverted");
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI callbacks
// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    g_anchor_ns = real_ns();
    patch_all();
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    revert_all();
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

    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = on_vm_init;
    cbs.VMDeath = on_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
