/*
 * jfr-throttle-override — educational vtable hack
 *
 * Patches JfrEventThrottler::next_window_params() (slot 3) — the virtual
 * method the JFR adaptive sampler calls at each window boundary to decide
 * how many events to allow in the next sampling window.
 *
 * The JFR event throttler is a feedback-control loop: it tracks the
 * observed event population per window and adjusts the sampling rate to
 * hit a user-configured target events/second.  Every JFR throttled event
 * (SocketRead, ObjectAllocation, etc.) goes through this one slot.
 *
 * Our replacement pins every window to 1 000 000 sample_points with a
 * 1 ms window — effectively disabling throttling and letting every event
 * through.  We also log the expired window's measured population so you
 * can see the live event rate the JVM was observing before we overrode it.
 *
 * Run with `-XX:StartFlightRecording=...` and a throttled event to see the
 * override take effect.  With real sampling enabled you can watch the
 * counters explode vs. the default throttled rate.
 *
 * Category: 🎓 Educational
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <atomic>
#include <stddef.h>

// ── opaque types ─────────────────────────────────────────────────────────────

struct JfrSamplerParams {
    size_t sample_points_per_window;
    size_t window_duration_ms;
    size_t window_lookback_count;
    mutable bool reconfigure;
};

// JfrSamplerWindow is opaque; we only read its measured_population_size.
// Layout from jfrAdaptiveSampler.hpp:
//   JfrSamplerParams _params;         // 4 * size_t + bool = 32+1 bytes -> padded to 40
//   int64_t _end_ticks;
//   size_t _sampling_interval;
//   size_t _projected_population_size;
//   volatile size_t _measured_population_size;   ← we read this
struct JfrSamplerWindowOpaque {
    JfrSamplerParams params;    // 40 bytes (3 size_t + bool + padding)
    int64_t end_ticks;          // 8 bytes
    size_t sampling_interval;   // 8 bytes
    size_t projected_population_size; // 8 bytes
    volatile size_t measured_population_size; // 8 bytes
};

using next_window_params_fn_t =
    const JfrSamplerParams& (*)(void* self, const JfrSamplerWindowOpaque* expired);

// ── globals ───────────────────────────────────────────────────────────────────

static hp::VtablePatch             g_patch;
static next_window_params_fn_t     g_orig = nullptr;
static std::atomic<uint64_t>       g_calls{0};

// Pinned params: sample everything, very short windows
static JfrSamplerParams g_max_params = {
    .sample_points_per_window = 1000000,
    .window_duration_ms       = 1,
    .window_lookback_count    = 1,
    .reconfigure              = true,
};

// ── replacement ───────────────────────────────────────────────────────────────

static const JfrSamplerParams& replacement_next_window_params(
        void* self, const JfrSamplerWindowOpaque* expired) {
    uint64_t n = g_calls.fetch_add(1) + 1;

    size_t measured = expired ? expired->measured_population_size : 0;
    HP_INFO("jfr-throttle-override: window #%lu  measured_population=%zu  "
            "-> pinning to 1M samples/1ms window",
            (unsigned long)n, measured);

    // Force reconfigure so the sampler applies our params immediately
    g_max_params.reconfigure = true;
    return g_max_params;
}

// ── agent ─────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* /*vm*/, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (!g_patch.apply(hp::slots::JFR_EVENT_THROTTLER_NEXT_WINDOW,
                       (void*)replacement_next_window_params)) {
        HP_ERR("jfr-throttle-override: vtable patch failed");
        return 1;
    }
    g_orig = (next_window_params_fn_t)g_patch.orig_fn;

    HP_INFO("jfr-throttle-override: JfrEventThrottler::next_window_params "
            "patched at slot 3 — all JFR throttling overridden to max rate");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    g_patch.revert();
    HP_INFO("jfr-throttle-override: %lu window boundaries intercepted; patch reverted",
            (unsigned long)g_calls.load());
}
