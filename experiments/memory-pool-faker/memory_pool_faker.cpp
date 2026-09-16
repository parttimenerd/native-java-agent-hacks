/*
 * memory-pool-faker — 🎉 fun vtable hack
 *
 * Patches G1EdenPool::get_memory_usage() (slot 4) — the method JMX calls to
 * report Eden space utilisation via MemoryMXBean and GarbageCollectorMXBean.
 *
 * Every call to ManagementFactory.getMemoryPoolMXBeans() and anything that
 * reads "G1 Eden Space" memory usage goes through this vtable slot.  Our
 * replacement divides the real used/committed figures by 100, making the
 * JVM's Eden pool look nearly empty to any JMX-based monitoring tool,
 * Grafana agent, or APM.  It logs the real numbers to stderr so you can
 * see exactly what was suppressed.
 *
 * ARM64 ABI: MemoryUsage is 32 bytes (4 × size_t), so it's returned via a
 * hidden pointer in x8.  We declare the replacement as returning MemoryUsage
 * by value so clang emits the correct x8 sret convention automatically.
 *
 * Category: 🎉 Fun
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <atomic>

// ── MemoryUsage layout (from memoryUsage.hpp) ─────────────────────────────────
struct MemoryUsage {
    size_t init_size;
    size_t used;
    size_t committed;
    size_t max_size;
};

// Matches the C++ virtual method signature:
//   MemoryUsage G1EdenPool::get_memory_usage()
// On ARM64 the sret buffer is passed in x8; clang handles this automatically
// when we declare the return type as MemoryUsage.
using get_memory_usage_fn_t = MemoryUsage (*)(void* self);

// ── globals ───────────────────────────────────────────────────────────────────

static hp::VtablePatch          g_patch;
static get_memory_usage_fn_t    g_orig = nullptr;
static std::atomic<uint64_t>    g_calls{0};

// ── replacement ───────────────────────────────────────────────────────────────

static MemoryUsage replacement_get_memory_usage(void* self) {
    MemoryUsage mu = g_orig(self);

    uint64_t n = g_calls.fetch_add(1) + 1;
    HP_INFO("memory-pool-faker: G1 Eden #%lu real: init=%zu used=%zu committed=%zu max=%zu",
            (unsigned long)n,
            mu.init_size, mu.used, mu.committed, mu.max_size);

    // Divide used and committed by 100 — Eden looks nearly empty
    mu.used      /= 100;
    mu.committed /= 100;

    HP_INFO("memory-pool-faker: G1 Eden #%lu faked: used=%zu committed=%zu (divided by 100)",
            (unsigned long)n, mu.used, mu.committed);
    return mu;
}

// ── agent ─────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* /*vm*/, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (!g_patch.apply(hp::slots::G1EDEN_POOL_GET_MEMORY_USAGE,
                       (void*)replacement_get_memory_usage)) {
        HP_ERR("memory-pool-faker: vtable patch failed");
        return 1;
    }
    g_orig = (get_memory_usage_fn_t)g_patch.orig_fn;

    HP_INFO("memory-pool-faker: G1EdenPool::get_memory_usage patched at slot 4");
    HP_INFO("memory-pool-faker: Eden memory stats will be deflated by 100x");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    g_patch.revert();
    HP_INFO("memory-pool-faker: %lu get_memory_usage calls intercepted; patch reverted",
            (unsigned long)g_calls.load());
}
