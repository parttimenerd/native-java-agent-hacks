/*
 * capacity_monitor: JVMTI agent patching G1CollectedHeap::capacity()
 * to log when the JVM queries heap capacity, revealing capacity changes.
 *
 * Demonstrates:
 *   - Patching const query methods
 *   - Per-instance patching where all threads see the same patch
 *
 * Options:
 *   -agentpath:libcapacity_monitor.dylib         — monitor capacity queries
 *   -agentpath:libcapacity_monitor.dylib=quiet   — suppress logging
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>

static std::atomic<int> g_capacity_queries(0);
static std::atomic<unsigned long> g_last_capacity(0);
static std::atomic<bool> g_cleanup_done(false);

// Original capacity() const function
typedef unsigned long (*capacity_t)(const void* heap);
static capacity_t g_original_capacity = nullptr;

// Replacement for G1CollectedHeap::capacity() const
static unsigned long replacement_capacity(const void* heap) {
    g_capacity_queries.fetch_add(1, std::memory_order_relaxed);

    capacity_t original = g_original_capacity;
    if (!original) {
        unsigned long fallback = g_last_capacity.load(std::memory_order_relaxed);
        HP_ERR(
            "capacity_monitor: original capacity() unavailable; returning last valid capacity=%lu",
            fallback);
        return fallback;
    }

    unsigned long cap = original(heap);
    g_last_capacity.store(cap, std::memory_order_relaxed);

    int query_count = g_capacity_queries.load(std::memory_order_relaxed);
    if (query_count % 1000 == 0) {
        HP_DBG("capacity_monitor: query #%d, capacity=%lu bytes", query_count, cap);
    }

    return cap;
}

static hp::AgentContext g_ctx("capacity-monitor");

static void cleanup_agent() {
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;

    g_ctx.revert_all();
    HP_INFO("capacity_monitor: cleanup complete (%d capacity queries, last capacity=%lu)",
            g_capacity_queries.load(std::memory_order_relaxed),
            g_last_capacity.load(std::memory_order_relaxed));
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    auto& p =
        // G1CollectedHeap::capacity() const — single zero-arg overload, virtual.
        g_ctx.patch_vtable(HP_SLOT_ARGS(G1CollectedHeap, capacity, const),
                           (capacity_t)replacement_capacity);
    if (!g_ctx.ok()) {
        HP_ERR("capacity_monitor: failed to patch");
        return 1;
    }
    g_original_capacity = p.orig;
    HP_INFO("capacity_monitor: patched G1CollectedHeap::capacity()");

    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    cleanup_agent();
}
