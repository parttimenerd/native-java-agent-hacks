/*
 * metaspace-grow-shrink-watch — observes Metaspace's grow/shrink threshold
 * decisions as the JVM makes them.
 *
 * After a GC that unloads classes, the JVM recomputes the Metaspace "high
 * water mark" via MetaspaceGC::compute_new_size(). That static function reads
 * the current committed size and the _shrink_factor damping percentage, then
 * rewrites the static MetaspaceGC::_capacity_until_GC threshold: raising it
 * lets Metaspace GROW before the next GC-induced collection; lowering it
 * SHRINKS the threshold so a GC is triggered sooner. Each call is one
 * grow/shrink/steady decision, and its outcome is exactly the sign of the
 * delta in _capacity_until_GC across the call.
 *
 * MetaspaceGC is a static utility class with NO vtable, so a VtablePatch is
 * impossible. Instead we use hp::InlinePatch on the compute_new_size() entry
 * (HP_FN resolves the single zero-arg overload by demangled name). The hook
 * snapshots _capacity_until_GC / _shrink_factor before and after delegating to
 * the original (through the bounce stub) and classifies the decision.
 *
 * compute_new_size() runs on the VMThread inside a GC epilogue with JVM locks
 * held, so the hook is strictly async-signal-safe (rule 8): plain loads of the
 * two statics, atomic counters, snprintf into a stack buffer + write(2) for
 * the verbose line — no stdio locks, no malloc, no JVM calls.
 * The two statics are located by their Itanium-mangled __DATA symbols via
 * hp::find_symbol (named through HP_MANGLE — never raw literals, rule 9).
 * All patches revert on VMDeath / Agent_OnUnload.
 *
 * Options: quiet | verbose (verbose logs each grow/shrink decision as made).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <unistd.h>

// MetaspaceGC::_capacity_until_GC — size_t; bytes of Metaspace that may be
// committed before the next GC-induced collection is triggered. The grow /
// shrink decision each compute_new_size() call makes is the sign of this
// field's delta across the call.
HP_MANGLE(metaspace_capacity_until_gc,
          "__ZN11MetaspaceGC18_capacity_until_GCE"); // MetaspaceGC::_capacity_until_GC (size_t)
// MetaspaceGC::_shrink_factor — uint; the percentage of the computed excess
// that the next shrink may give back.  compute_new_size() maintains it as
// damping: reset to 0 by any call that does not shrink, otherwise stepped
// 0 -> 10 -> 40 -> 100 on successive shrink attempts.
HP_MANGLE(metaspace_shrink_factor,
          "__ZN11MetaspaceGC14_shrink_factorE"); // MetaspaceGC::_shrink_factor (uint)

using compute_new_size_fn_t = void (*)();

static hp::AgentContext g_ctx("metaspace-grow-shrink-watch");
static compute_new_size_fn_t g_orig = nullptr;

static volatile size_t* g_capacity_until_gc = nullptr; // MetaspaceGC::_capacity_until_GC
static volatile uint32_t* g_shrink_factor = nullptr;   // MetaspaceGC::_shrink_factor

// Decision counters.
static std::atomic<uint64_t> g_calls{0};
static std::atomic<uint64_t> g_grows{0};
static std::atomic<uint64_t> g_shrinks{0};
static std::atomic<uint64_t> g_steady{0};
// Trajectory of the threshold itself (bytes).
static std::atomic<uint64_t> g_cap_min{UINT64_MAX};
static std::atomic<uint64_t> g_cap_max{0};

static void track_cap(uint64_t cap) {
    uint64_t lo = g_cap_min.load(std::memory_order_relaxed);
    while (cap < lo && !g_cap_min.compare_exchange_weak(lo, cap, std::memory_order_relaxed)) {}
    uint64_t hi = g_cap_max.load(std::memory_order_relaxed);
    while (cap > hi && !g_cap_max.compare_exchange_weak(hi, cap, std::memory_order_relaxed)) {}
}

// Runs on the VMThread inside a GC epilogue — async-signal-safe only.
static void hook_compute_new_size() {
    size_t cap_before = g_capacity_until_gc ? *g_capacity_until_gc : 0;
    uint32_t shrink_req = g_shrink_factor ? *g_shrink_factor : 0;

    g_orig(); // delegate to the real compute_new_size via the bounce stub

    size_t cap_after = g_capacity_until_gc ? *g_capacity_until_gc : 0;

    g_calls.fetch_add(1, std::memory_order_relaxed);
    track_cap((uint64_t)cap_after);

    const char* decision = "steady";
    if (cap_after > cap_before) {
        g_grows.fetch_add(1, std::memory_order_relaxed);
        decision = "grow";
    } else if (cap_after < cap_before) {
        g_shrinks.fetch_add(1, std::memory_order_relaxed);
        decision = "shrink";
    } else {
        g_steady.fetch_add(1, std::memory_order_relaxed);
    }

    if (hp::g_log_level >= 2) {
        char buf[256];
        int n = snprintf(buf, sizeof(buf),
                         "[metaspace-gsw] %s: capacity_until_GC %zu -> %zu bytes "
                         "(shrink_factor=%u)\n",
                         decision, cap_before, cap_after, shrink_req);
        if (n > 0) {
            if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
            ssize_t ignored = write(STDERR_FILENO, buf, (size_t)n);
            (void)ignored;
        }
    }
}

static void print_report() {
    uint64_t calls = g_calls.load();
    uint64_t cap_min = g_cap_min.load();
    fprintf(stderr,
            "[metaspace-gsw] %llu threshold decisions: %llu grow, %llu shrink, %llu steady\n",
            (unsigned long long)calls, (unsigned long long)g_grows.load(),
            (unsigned long long)g_shrinks.load(), (unsigned long long)g_steady.load());
    if (calls > 0 && cap_min != UINT64_MAX) {
        fprintf(stderr, "[metaspace-gsw] capacity_until_GC ranged %llu .. %llu bytes\n",
                (unsigned long long)cap_min, (unsigned long long)g_cap_max.load());
    }
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    if (g_cleaned.exchange(true)) return;
    print_report();
    g_ctx.shutdown();
    HP_INFO("metaspace-grow-shrink-watch: patches reverted");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("metaspace-grow-shrink-watch: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    // Locate the two statics before patching so a missing symbol fails cleanly.
    g_capacity_until_gc = (volatile size_t*)hp::find_symbol("libjvm", metaspace_capacity_until_gc);
    g_shrink_factor = (volatile uint32_t*)hp::find_symbol("libjvm", metaspace_shrink_factor);
    if (!g_capacity_until_gc || !g_shrink_factor) {
        HP_ERR("metaspace-grow-shrink-watch: MetaspaceGC statics not found (capacity=%p shrink=%p) "
               "— refusing to load",
               (void*)g_capacity_until_gc, (void*)g_shrink_factor);
        return JNI_ERR;
    }

    auto& p = g_ctx.patch_inline(HP_FN(MetaspaceGC, compute_new_size),
                                 (compute_new_size_fn_t)hook_compute_new_size);
    if (!g_ctx.ok()) {
        HP_ERR("metaspace-grow-shrink-watch: compute_new_size inline patch failed");
        return JNI_ERR;
    }
    g_orig = p.orig; // bounce stub typed as the original signature
    HP_INFO("metaspace-grow-shrink-watch: patched MetaspaceGC::compute_new_size "
            "(capacity_until_GC=%p shrink_factor=%p)",
            (void*)g_capacity_until_gc, (void*)g_shrink_factor);

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "metaspace-grow-shrink-watch", cbs, {JVMTI_EVENT_VM_DEATH})) {
        g_ctx.shutdown(); // no VMDeath callback will ever run to undo it
        return JNI_ERR;
    }
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
