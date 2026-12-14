/*
 * jfr-throttle-override — disable JFR's adaptive event throttling
 *
 * JFR throttles high-volume events (jdk.ObjectAllocationSample, ...) with an
 * adaptive sampler: at every sampling-window boundary it asks the event's
 * JfrEventThrottler for the next window's parameters via the virtual
 * JfrEventThrottler::next_window_params(const JfrSamplerWindow*).
 *
 * This agent patches that vtable slot (index resolved at load time) with a
 * replacement that always returns "1 000 000 samples per 1 ms window" and
 * sets `reconfigure`, so every window is effectively unthrottled. Observable
 * effect: a recording with `throttle=100/s` keeps thousands of samples/s.
 *
 * The replacement runs on whichever Java thread crosses a window boundary
 * while emitting an event, so it only bumps an atomic counter and logs the
 * first few windows (rule 8). The patch is reverted on VMDeath/Agent_OnUnload.
 *
 * Category: 🎓 Educational
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <atomic>
#include <stddef.h>

// Mirror of JfrSamplerParams (jfrAdaptiveSampler.hpp). Needed because the
// replacement must *return* one by reference; the expired-window argument is
// treated as opaque.
struct JfrSamplerParams {
    size_t sample_points_per_window;
    size_t window_duration_ms;
    size_t window_lookback_count;
    mutable bool reconfigure;
};

using next_window_params_fn_t = const JfrSamplerParams& (*)(void* self, const void* expired);

// ── globals ───────────────────────────────────────────────────────────────────

static hp::AgentContext g_ctx("jfr-throttle-override");
static std::atomic<uint64_t> g_calls{0};

// Pinned params: sample everything, very short windows
static JfrSamplerParams g_max_params = {
    .sample_points_per_window = 1000000,
    .window_duration_ms = 1,
    .window_lookback_count = 1,
    .reconfigure = true,
};

// ── replacement ───────────────────────────────────────────────────────────────

static const JfrSamplerParams& replacement_next_window_params(void* /*self*/,
                                                              const void* /*expired*/) {
    uint64_t n = g_calls.fetch_add(1) + 1;

    // Rule 8: runs inside JVM event-emission machinery — no unbounded
    // fprintf. Log the first few windows for the demo, then only rarely.
    if (n <= 3 || (n & 0xFFFF) == 0) {
        HP_INFO("jfr-throttle-override: window #%lu -> pinning to 1M samples/1ms window",
                (unsigned long)n);
    }

    // Force reconfigure so the sampler applies our params immediately
    g_max_params.reconfigure = true;
    return g_max_params;
}

// ── agent ─────────────────────────────────────────────────────────────────────

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_ctx.shutdown();
    HP_INFO("jfr-throttle-override: %lu window boundaries intercepted; patch reverted",
            (unsigned long)g_calls.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("jfr-throttle-override: GetEnv failed");
        return JNI_ERR;
    }

    int slot = hp::find_vtable_slot(JFR_EVENT_THROTTLER_NEXT_WINDOW);
    if (slot < 0) {
        HP_ERR("jfr-throttle-override: slot resolution failed");
        return JNI_ERR;
    }
    // The original is never called: every window gets the pinned params.
    g_ctx.patch_vtable<next_window_params_fn_t>(JFR_EVENT_THROTTLER_NEXT_WINDOW,
                                                replacement_next_window_params);
    if (!g_ctx.ok()) {
        HP_ERR("jfr-throttle-override: vtable patch failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "jfr-throttle-override", cbs, {JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    HP_INFO("jfr-throttle-override: JfrEventThrottler::next_window_params "
            "patched at slot %d — all JFR throttling overridden to max rate",
            slot);
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
