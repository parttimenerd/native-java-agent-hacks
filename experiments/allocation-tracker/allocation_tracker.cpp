/*
 * allocation_tracker: JVMTI agent that observes heap allocation volume by
 * patching BOTH G1 allocation entry points:
 *
 *   G1CollectedHeap::allocate_new_tlab(min, requested, actual)
 *       — the fast-path TLAB refill: fires whenever a mutator thread's
 *         thread-local allocation buffer runs out. Counted per refill
 *         (chunk), not per object.
 *   G1CollectedHeap::mem_allocate(word_size[, gc_overhead_limit_was_exceeded])
 *       — the slow path reached when an allocation must go straight to the
 *         heap, including humongous objects (>= 1/2 G1 region size).
 *         JDK ≤25: mem_allocate(unsigned long, bool*)
 *         JDK 26+: mem_allocate(unsigned long)  — bool* parameter removed
 *
 * Patching ONLY mem_allocate silently counts nothing for ordinary workloads:
 * small-object churn is served from TLABs and never reaches the slow path,
 * so both entry points are needed.
 *
 * Demonstrates:
 *   - Shared vtable patching with hp::AgentContext (two slots, one GC vtable)
 *   - Calling through the original method
 *   - Statistics collection during VM lifetime
 *   - VMDeath + Agent_OnUnload sharing one cleanup path (AGENTS.md rule 6)
 *
 * Options:
 *   -agentpath:liballocation_tracker.dylib         — track allocations
 *   -agentpath:liballocation_tracker.dylib=quiet   — suppress logging
 *                                                    (including the report)
 *
 * Both hooks run on mutator threads inside the allocation path, so they only
 * bump relaxed atomics before tail-calling the original (rule 8).  The patches
 * are installed in Agent_OnLoad, before the heap exists, so the g_original_*
 * pointers are always set before any hook can fire.
 *
 * Verified on: SapMachine 25, 26 aarch64 macOS Sequoia.
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <cstdint>

// Statistics: slow path (mem_allocate) and TLAB refills (allocate_new_tlab)
static std::atomic<uint64_t> g_slow_bytes(0);
static std::atomic<uint64_t> g_slow_allocs(0);
static std::atomic<uint64_t> g_tlab_bytes(0);
static std::atomic<uint64_t> g_tlab_refills(0);

// Original function pointer types for the two JDK variants of mem_allocate.
// JDK ≤25: mem_allocate(unsigned long word_size, bool* gc_overhead_limit_was_exceeded)
// JDK 26+: mem_allocate(unsigned long word_size)  — bool* parameter removed
typedef void* (*mem_allocate_v1_t)(void* heap, unsigned long word_size,
                                   bool* gc_overhead_limit_was_exceeded);
typedef void* (*mem_allocate_v2_t)(void* heap, unsigned long word_size);
typedef void* (*allocate_new_tlab_t)(void* heap, unsigned long min_size,
                                     unsigned long requested_size, unsigned long* actual_size);

static mem_allocate_v1_t g_original_mem_allocate_v1 = nullptr; // JDK ≤25
static mem_allocate_v2_t g_original_mem_allocate_v2 = nullptr; // JDK 26+
static allocate_new_tlab_t g_original_allocate_new_tlab = nullptr;

// Replacement for JDK ≤25 mem_allocate(unsigned long, bool*).
static void* replacement_mem_allocate_v1(void* heap, unsigned long word_size,
                                         bool* gc_overhead_limit_was_exceeded) {
    g_slow_bytes.fetch_add(word_size * 8, std::memory_order_relaxed);
    g_slow_allocs.fetch_add(1, std::memory_order_relaxed);
    return g_original_mem_allocate_v1(heap, word_size, gc_overhead_limit_was_exceeded);
}

// Replacement for JDK 26+ mem_allocate(unsigned long).
static void* replacement_mem_allocate_v2(void* heap, unsigned long word_size) {
    g_slow_bytes.fetch_add(word_size * 8, std::memory_order_relaxed);
    g_slow_allocs.fetch_add(1, std::memory_order_relaxed);
    return g_original_mem_allocate_v2(heap, word_size);
}

// G1CollectedHeap::allocate_new_tlab() — fast path: a mutator thread ran out
// of TLAB and asked the heap for a fresh chunk. Sizes are in words.
static void* replacement_allocate_new_tlab(void* heap, unsigned long min_size,
                                           unsigned long requested_size,
                                           unsigned long* actual_size) {
    g_tlab_bytes.fetch_add(requested_size * 8, std::memory_order_relaxed);
    g_tlab_refills.fetch_add(1, std::memory_order_relaxed);
    return g_original_allocate_new_tlab(heap, min_size, requested_size, actual_size);
}

static hp::AgentContext g_ctx("allocation-tracker");
static std::atomic<bool> g_cleaned_up{false};

// Cross-JDK: mem_allocate signature changed in JDK 26 (bool* parameter removed)
HP_MANGLE(k_mem_alloc_v2_sym,
          "__ZN15G1CollectedHeap12mem_allocateEm"); // G1CollectedHeap::mem_allocate(unsigned long)
HP_MANGLE(k_mem_alloc_v1_sym,
          "__ZN15G1CollectedHeap12mem_allocateEmPb"); // mem_allocate(unsigned long, bool*)

// ---------------------------------------------------------------------------
// Shutdown: print statistics and revert both patches. Runs exactly once —
// VMDeath and Agent_OnUnload share this exact path (AGENTS.md rule 6).
// ---------------------------------------------------------------------------
static void shutdown_cleanup(const char* via) {
    bool expected = false;
    if (!g_cleaned_up.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;

    uint64_t slow_n = g_slow_allocs.load(std::memory_order_relaxed);
    uint64_t slow_b = g_slow_bytes.load(std::memory_order_relaxed);
    uint64_t tlab_n = g_tlab_refills.load(std::memory_order_relaxed);
    uint64_t tlab_b = g_tlab_bytes.load(std::memory_order_relaxed);

    HP_INFO("allocation_tracker statistics (%s):", via);
    HP_INFO("  slow-path (mem_allocate) allocations: %llu, %llu bytes", (unsigned long long)slow_n,
            (unsigned long long)slow_b);
    HP_INFO("  TLAB refills (allocate_new_tlab):   %llu, %llu bytes requested",
            (unsigned long long)tlab_n, (unsigned long long)tlab_b);
    HP_INFO("  total allocations: %llu", (unsigned long long)(slow_n + tlab_n));
    HP_INFO("  total bytes tracked: %llu", (unsigned long long)(slow_b + tlab_b));

    g_ctx.shutdown();
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    shutdown_cleanup("VMDeath");
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("allocation_tracker: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    // G1CollectedHeap::mem_allocate — slow path.
    // JDK ≤25 uses mem_allocate(unsigned long, bool*); JDK 26+ dropped the bool*.
    // Probe which variant the loaded libjvm exports, then patch only that one.
    const bool have_v2 = hp::find_symbol_quiet("libjvm", k_mem_alloc_v2_sym) != nullptr;
    if (have_v2) {
        auto& p = g_ctx.patch_vtable(HP_SLOT_ARGS(G1CollectedHeap, mem_allocate, unsigned long),
                                     (mem_allocate_v2_t)replacement_mem_allocate_v2);
        if (!g_ctx.ok()) {
            HP_ERR("allocation_tracker: failed to patch G1CollectedHeap::mem_allocate() [JDK 26+]");
            return JNI_ERR;
        }
        g_original_mem_allocate_v2 = p.orig;
        HP_INFO(
            "allocation_tracker: patched G1CollectedHeap::mem_allocate(unsigned long) [JDK 26+]");
    } else {
        auto& p =
            g_ctx.patch_vtable(HP_SLOT_ARGS(G1CollectedHeap, mem_allocate, unsigned long, bool*),
                               (mem_allocate_v1_t)replacement_mem_allocate_v1);
        if (!g_ctx.ok()) {
            HP_ERR("allocation_tracker: failed to patch G1CollectedHeap::mem_allocate() [JDK ≤25]");
            return JNI_ERR;
        }
        g_original_mem_allocate_v1 = p.orig;
        HP_INFO("allocation_tracker: patched G1CollectedHeap::mem_allocate(unsigned long, bool*) "
                "[JDK ≤25]");
    }

    // G1CollectedHeap::allocate_new_tlab(unsigned long, unsigned long,
    // unsigned long*) — fast-path TLAB refill. Optional: signature matches
    // SapMachine/OpenJDK 25; if it moves in a future JDK, the agent still
    // tracks the slow path alone.
    auto& p_tlab = g_ctx.patch_vtable(HP_SLOT_ARGS(G1CollectedHeap, allocate_new_tlab,
                                                   unsigned long, unsigned long, unsigned long*),
                                      (allocate_new_tlab_t)replacement_allocate_new_tlab);
    if (p_tlab.is_active()) {
        g_original_allocate_new_tlab = p_tlab.orig;
        HP_INFO("allocation_tracker: successfully patched G1CollectedHeap::allocate_new_tlab()");
    } else {
        HP_INFO("allocation_tracker: allocate_new_tlab slot not found — slow path only");
    }

    // Registered last: on any earlier failure the JVM aborts startup anyway.
    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = on_vm_death;
    if (!hp::setup_events(jvmti, "allocation-tracker", cbs, {JVMTI_EVENT_VM_DEATH})) {
        g_ctx.shutdown(); // no VMDeath callback will ever run to undo the patches
        return JNI_ERR;
    }
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    shutdown_cleanup("Agent_OnUnload");
}
