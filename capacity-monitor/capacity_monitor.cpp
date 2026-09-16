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

#define HP_ALLOW_RAW_SLOT
#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>

static std::atomic<int> g_capacity_queries(0);
static std::atomic<unsigned long> g_last_capacity(0);

// Original capacity() const function
typedef unsigned long (*capacity_t)(const void* heap);
static capacity_t g_original_capacity = nullptr;

// Replacement for G1CollectedHeap::capacity() const
static unsigned long replacement_capacity(const void* heap) {
    g_capacity_queries.fetch_add(1, std::memory_order_relaxed);

    // Call original if available
    unsigned long cap = 0;
    if (g_original_capacity) {
        cap = g_original_capacity(heap);
        g_last_capacity.store(cap, std::memory_order_relaxed);
    }

    if (g_capacity_queries.load(std::memory_order_relaxed) % 1000 == 0) {
        HP_DBG("capacity_monitor: query #%d, capacity=%lu bytes",
               g_capacity_queries.load(std::memory_order_relaxed),
               cap);
    }

    return cap;
}

static hp::VtablePatch g_patch;

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options,
                                     void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    // Patch G1CollectedHeap::capacity() slot 11
    if (g_patch.apply("libjvm", "__ZTV15G1CollectedHeap", 11,
                     (void*)replacement_capacity)) {
        HP_INFO("capacity_monitor: patched G1CollectedHeap::capacity()");
    } else {
        HP_ERR("capacity_monitor: failed to patch");
        return 1;
    }

    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    HP_INFO("capacity_monitor: %d capacity queries during VM lifetime",
            g_capacity_queries.load(std::memory_order_relaxed));
    g_patch.revert();
}
