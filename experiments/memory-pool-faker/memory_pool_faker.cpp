/*
 * memory-pool-faker — 🎉 fun vtable hack
 *
 * Patches G1EdenPool::get_memory_usage() (vtable slot resolved at load time;
 * slot 4 on SapMachine 25) — the method behind
 * MemoryPoolMXBean("G1 Eden Space").getUsage(). The replacement calls the
 * original and divides `used` and `committed` by 100, so monitoring tools see
 * a nearly empty Eden. The heap itself is untouched. Only G1 has this pool:
 * under other collectors the patch is installed but never called.
 *
 * Category: 🎉 Fun
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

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
// MemoryUsage is returned via a hidden sret buffer (x8 on aarch64, hidden
// first argument in rdi on x86_64); declaring the real return type lets the
// compiler follow the same ABI as libjvm.
using get_memory_usage_fn_t = MemoryUsage (*)(void* self);

// ── globals ───────────────────────────────────────────────────────────────────

static hp::AgentContext g_ctx("memory-pool-faker");
static get_memory_usage_fn_t g_orig = nullptr;
static std::atomic<uint64_t> g_calls{0};

// ── replacement ───────────────────────────────────────────────────────────────

static MemoryUsage replacement_get_memory_usage(void* self) {
    MemoryUsage mu = g_orig(self);

    uint64_t n = g_calls.fetch_add(1) + 1;
    // Log path is NOT the hot path (JMX polls are rare in practice), but an
    // unthrottled 2×fprintf per call turns any monitoring dashboard into
    // 8 M stderr lines/min (measured). Keep counters exact, throttle text:
    // first 20 calls, then every 100 000th.
    bool talk = n <= 20 || (n % 100000) == 0;
    if (talk) {
        HP_INFO("memory-pool-faker: G1 Eden #%lu real: init=%zu used=%zu committed=%zu max=%zu",
                (unsigned long)n, mu.init_size, mu.used, mu.committed, mu.max_size);
    }

    // Divide used and committed by 100 — Eden looks nearly empty
    mu.used /= 100;
    mu.committed /= 100;

    if (talk) {
        HP_INFO("memory-pool-faker: G1 Eden #%lu faked: used=%zu committed=%zu (divided by 100)",
                (unsigned long)n, mu.used, mu.committed);
    }
    return mu;
}

// ── agent ─────────────────────────────────────────────────────────────────────

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_ctx.shutdown();
    HP_INFO("memory-pool-faker: %lu get_memory_usage calls intercepted; patch reverted",
            (unsigned long)g_calls.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("memory-pool-faker: GetEnv failed");
        return JNI_ERR;
    }

    int slot = hp::find_vtable_slot(G1EDEN_POOL_GET_MEMORY_USAGE);
    if (slot < 0) {
        HP_ERR("memory-pool-faker: slot resolution failed");
        return JNI_ERR;
    }
    auto& p = g_ctx.patch_vtable<get_memory_usage_fn_t>(G1EDEN_POOL_GET_MEMORY_USAGE,
                                                        replacement_get_memory_usage);
    if (!g_ctx.ok()) {
        HP_ERR("memory-pool-faker: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "memory-pool-faker", cbs, {JVMTI_EVENT_VM_DEATH})) return JNI_ERR;

    HP_INFO("memory-pool-faker: G1EdenPool::get_memory_usage patched at slot %d", slot);
    HP_INFO("memory-pool-faker: Eden memory stats will be deflated by 100x");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
