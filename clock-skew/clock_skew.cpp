/*
 * clock-skew: patches os::javaTimeMillis() and os::javaTimeNanos() in libjvm
 * to multiply elapsed time by a configurable factor.
 *
 * Technique: 16-byte inline trampoline written directly into libjvm __TEXT.
 *   The first 16 bytes of each target function are overwritten with:
 *     ldr x9, #8   ; load 64-bit replacement address from PC+8
 *     br  x9       ; branch to replacement
 *     .quad <addr> ; replacement function address
 *   Avoids MAP_JIT pages entirely — libjvm __TEXT is always executable regardless
 *   of pthread_jit_write_protect_np state.  We use vm_protect(RW) to write, then
 *   restore vm_protect(RX).
 *   On VMDeath, the original 16 bytes are restored.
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

// Save 16 bytes (4 instructions) per function
static uint8_t g_orig_millis[16] = {};
static uint8_t g_orig_nanos[16]  = {};
static void*   g_millis_fn       = nullptr;
static void*   g_nanos_fn        = nullptr;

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

// Replacement functions: no arguments, return int64_t (jlong) in x0.
// Declared __attribute__((noinline)) to guarantee stable addresses.
static __attribute__((noinline)) int64_t replacement_millis() {
    return (int64_t)(skew_ns() / 1000000ULL);
}

static __attribute__((noinline)) int64_t replacement_nanos() {
    return (int64_t)skew_ns();
}

// ─────────────────────────────────────────────────────────────────────────────
// Inline trampoline: write 16 bytes into fn's __TEXT entry
//   Instruction layout at fn:
//     [+0]  ldr x9, #8       0x58000049
//     [+4]  br  x9           0xD61F0120
//     [+8]  .quad <target>   8-byte address of replacement
//
// We use hp::make_writable (vm_protect RW) to write and restore RX after.
// This works because libjvm __TEXT is protected by Mach vm_protect, not the
// MAP_JIT mechanism, so it is unaffected by pthread_jit_write_protect_np.
// ─────────────────────────────────────────────────────────────────────────────

static bool install_inline_tramp(void* fn, void* replacement, uint8_t* saved) {
    if (!hp::make_writable(fn, 16)) return false;

    // Save original 16 bytes
    memcpy(saved, fn, 16);

    // Write trampoline
    uint8_t stub[16];
    uint32_t ldr_x9  = 0x58000049u; // ldr x9, #8
    uint32_t br_x9   = 0xD61F0120u; // br x9
    uint64_t target  = (uint64_t)replacement;
    memcpy(stub + 0, &ldr_x9,  4);
    memcpy(stub + 4, &br_x9,   4);
    memcpy(stub + 8, &target,  8);
    memcpy(fn, stub, 16);

    __builtin___clear_cache(fn, (char*)fn + 16);
    hp::restore_protection(fn, 16, VM_PROT_READ | VM_PROT_EXECUTE);
    return true;
}

static void restore_fn(void* fn, const uint8_t* saved) {
    if (!fn) return;
    if (!hp::make_writable(fn, 16)) return;
    memcpy(fn, saved, 16);
    __builtin___clear_cache(fn, (char*)fn + 16);
    hp::restore_protection(fn, 16, VM_PROT_READ | VM_PROT_EXECUTE);
}

// ─────────────────────────────────────────────────────────────────────────────
// Apply / revert all patches
// ─────────────────────────────────────────────────────────────────────────────

static bool patch_all() {
    // Actual mangled names from SapMachine 25 aarch64:
    //   nm -U $JAVA_HOME/lib/server/libjvm.dylib | grep -i javatime
    g_millis_fn = hp::find_symbol("libjvm", "__ZN2os14javaTimeMillisEv");
    g_nanos_fn  = hp::find_symbol("libjvm", "__ZN2os13javaTimeNanosEv");
    if (!g_millis_fn || !g_nanos_fn) {
        HP_ERR("clock-skew: could not find javaTime symbols in libjvm");
        return false;
    }
    HP_DBG("clock-skew: millis=%p nanos=%p", g_millis_fn, g_nanos_fn);
    HP_DBG("clock-skew: replacement_millis=%p replacement_nanos=%p",
           (void*)replacement_millis, (void*)replacement_nanos);

    bool ok = true;
    ok &= install_inline_tramp(g_millis_fn, (void*)replacement_millis, g_orig_millis);
    ok &= install_inline_tramp(g_nanos_fn,  (void*)replacement_nanos,  g_orig_nanos);

    if (ok) {
        g_patched = true;
        HP_INFO("clock-skew: patched javaTimeMillis + javaTimeNanos (multiplier=%.3f)", g_multiplier);
    }
    return ok;
}

static void revert_all() {
    if (!g_patched.exchange(false)) return;
    restore_fn(g_millis_fn, g_orig_millis);
    restore_fn(g_nanos_fn,  g_orig_nanos);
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

    // Parse multiplier from options (anything that isn't a log-level keyword)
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
