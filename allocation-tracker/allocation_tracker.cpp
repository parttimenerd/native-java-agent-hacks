/*
 * allocation_tracker: JVMTI agent patching G1CollectedHeap::mem_allocate()
 * to observe heap allocation sizes and frequencies.
 *
 * Demonstrates:
 *   - Shared vtable patching with hp::AgentContext
 *   - Calling through the original method
 *   - Statistics collection during VM lifetime
 *
 * Options:
 *   -agentpath:liballocation_tracker.dylib         — track allocations
 *   -agentpath:liballocation_tracker.dylib=quiet   — suppress logging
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

// Global state for tracking allocations
static std::atomic<uint64_t> g_total_allocated(0);
static std::atomic<int> g_total_allocations(0);

// Original mem_allocate function signature
typedef void* (*mem_allocate_t)(void* heap, unsigned long size,
                                bool* gc_overhead_limit_was_exceeded);

// Save the original function pointer
static mem_allocate_t g_original_mem_allocate = nullptr;

// Replacement for G1CollectedHeap::mem_allocate()
static void* replacement_mem_allocate(void* heap, unsigned long size,
                                      bool* gc_overhead_limit_was_exceeded) {
    g_total_allocated.fetch_add(size, std::memory_order_relaxed);
    g_total_allocations.fetch_add(1, std::memory_order_relaxed);

    if (g_total_allocations.load(std::memory_order_relaxed) % 10000 == 0) {
        HP_INFO("allocation_tracker: %d allocations, %llu bytes total",
                g_total_allocations.load(std::memory_order_relaxed),
                (unsigned long long)g_total_allocated.load(std::memory_order_relaxed));
    }

    if (g_original_mem_allocate) {
        return g_original_mem_allocate(heap, size, gc_overhead_limit_was_exceeded);
    }
    return nullptr;
}

static hp::AgentContext g_ctx("allocation-tracker");

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    // G1CollectedHeap::mem_allocate(unsigned long, bool*) — single overload, args
    // verified against libjvm symbols.
    auto& p = g_ctx.patch_vtable(HP_SLOT_ARGS(G1CollectedHeap, mem_allocate, unsigned long, bool*),
                                 (mem_allocate_t)replacement_mem_allocate);
    if (!g_ctx.ok()) {
        HP_ERR("allocation_tracker: failed to patch G1CollectedHeap::mem_allocate()");
        return 1;
    }
    g_original_mem_allocate = p.orig;
    HP_INFO("allocation_tracker: successfully patched G1CollectedHeap::mem_allocate()");

    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    uint64_t total_bytes = g_total_allocated.load(std::memory_order_relaxed);
    int total_allocs = g_total_allocations.load(std::memory_order_relaxed);

    HP_INFO("allocation_tracker statistics:");
    HP_INFO("  total allocations: %d", total_allocs);
    HP_INFO("  total bytes allocated: %llu", (unsigned long long)total_bytes);
    if (total_allocs > 0) {
        HP_INFO("  average allocation size: %llu bytes",
                (unsigned long long)(total_bytes / total_allocs));
    }

    g_ctx.revert_all();
}
