/*
 * handshake-watch — times and counts all-threads JVM handshakes.
 *
 * A "handshake all threads" operation runs a closure on every Java thread,
 * coordinated by the VMThread (used by deoptimization after a class-hierarchy
 * change, JFR, JVMTI, monitor deflation, …).  Each one is a global pause source
 * under observability load.  This agent patches VM_HandshakeAllThreads::doit
 * (a concrete VM_Operation) to count how many occur and how long they take, and
 * prints a summary at VMDeath — useful for diagnosing mysterious latency spikes
 * when JFR/JVMTI sampling is active.
 *
 * The doit runs on the VMThread inside a VM operation, so the replacement is
 * strictly async-signal-safe (rule 8): atomics + clock_gettime, and (verbose
 * only) snprintf into a stack buffer + write(2) — no stdio locks, no
 * allocation, no JVM calls.  All patches revert on VMDeath/Agent_OnUnload.
 *
 * Options: quiet | verbose (verbose logs each handshake's duration as it happens).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux.
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <jvmti.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <unistd.h>

using doit_fn_t = void (*)(void*);

static hp::AgentContext g_ctx("handshake-watch");
static doit_fn_t g_orig = nullptr;

static std::atomic<uint64_t> g_count{0};
static std::atomic<uint64_t> g_total_ns{0};
static std::atomic<uint64_t> g_max_ns{0};

static uint64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// Runs on the VMThread inside a VM operation — async-signal-safe only.
static void hook_doit(void* self) {
    uint64_t t0 = now_ns();
    g_orig(self);
    uint64_t dt = now_ns() - t0;
    g_count.fetch_add(1, std::memory_order_relaxed);
    g_total_ns.fetch_add(dt, std::memory_order_relaxed);
    // lock-free max
    uint64_t prev = g_max_ns.load(std::memory_order_relaxed);
    while (dt > prev && !g_max_ns.compare_exchange_weak(prev, dt, std::memory_order_relaxed)) {}
    if (hp::g_log_level >= 2) {
        // Not HP_INFO: fprintf could block on a stdio lock held by a paused thread.
        char buf[96];
        int len = snprintf(buf, sizeof(buf), "handshake-watch: handshake took %llu us\n",
                           (unsigned long long)(dt / 1000));
        if (len > 0)
            write(STDERR_FILENO, buf, (size_t)len < sizeof(buf) ? (size_t)len : sizeof(buf) - 1);
    }
}

static void print_report() {
    uint64_t n = g_count.load();
    fprintf(stderr, "[handshake-watch] %llu all-threads handshakes, %.2f ms total, max %.2f ms\n",
            (unsigned long long)n, g_total_ns.load() / 1e6, g_max_ns.load() / 1e6);
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    if (g_cleaned.exchange(true)) return;
    print_report();
    g_ctx.shutdown();
    HP_INFO("handshake-watch: patches reverted");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("handshake-watch: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    auto& p = g_ctx.patch_vtable<doit_fn_t>(HANDSHAKE_ALL_DOIT, hook_doit);
    if (!g_ctx.ok()) {
        HP_ERR("handshake-watch: VM_HandshakeAllThreads::doit patch failed — agent inert");
        return JNI_ERR;
    }
    g_orig = p.orig;
    HP_INFO("handshake-watch: patched VM_HandshakeAllThreads::doit");

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "handshake-watch", cbs, {JVMTI_EVENT_VM_DEATH})) return JNI_ERR;
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
