/*
 * jfr-throttle-override — educational vtable hack
 *
 * Patches JfrEventThrottler::next_window_params() (slot resolved at runtime)
 * — the virtual method the JFR adaptive sampler calls at each window boundary
 * to decide how many events to allow in the next sampling window.
 *
 * Category: 🎓 Educational
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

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
    JfrSamplerParams params;                  // 40 bytes (3 size_t + bool + padding)
    int64_t end_ticks;                        // 8 bytes
    size_t sampling_interval;                 // 8 bytes
    size_t projected_population_size;         // 8 bytes
    volatile size_t measured_population_size; // 8 bytes
};

using next_window_params_fn_t = const JfrSamplerParams& (*)(void* self,
                                                            const JfrSamplerWindowOpaque* expired);

// ── globals ───────────────────────────────────────────────────────────────────

static hp::AgentContext g_ctx("jfr-throttle-override");
static next_window_params_fn_t g_orig = nullptr;
static std::atomic<uint64_t> g_calls{0};

// Pinned params: sample everything, very short windows
static JfrSamplerParams g_max_params = {
    .sample_points_per_window = 1000000,
    .window_duration_ms = 1,
    .window_lookback_count = 1,
    .reconfigure = true,
};

// ── replacement ───────────────────────────────────────────────────────────────

static const JfrSamplerParams&
replacement_next_window_params(void* self, const JfrSamplerWindowOpaque* expired) {
    uint64_t n = g_calls.fetch_add(1) + 1;

    // Rule 8: this hook runs on the JFR sampler thread inside JVM machinery —
    // no unbounded fprintf. Log the first few windows for the demo, then only
    // rarely.
    if (n <= 3 || (n & 0xFFFF) == 0) {
        size_t measured = expired ? expired->measured_population_size : 0;
        HP_INFO("jfr-throttle-override: window #%lu  measured_population=%zu  "
                "-> pinning to 1M samples/1ms window",
                (unsigned long)n, measured);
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
    auto& p = g_ctx.patch_vtable(JFR_EVENT_THROTTLER_NEXT_WINDOW,
                                 (next_window_params_fn_t)replacement_next_window_params);
    if (!g_ctx.ok()) {
        HP_ERR("jfr-throttle-override: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = p.orig;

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
