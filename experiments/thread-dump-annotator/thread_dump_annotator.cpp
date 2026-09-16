/*
 * thread-dump-annotator — request-source + context annotations for
 * `jcmd <pid> Thread.print`
 *
 * Patches ThreadDumpDCmd::execute(DCmdSource, JavaThread*) (vtable slot 2,
 * verified) — the single choke point that every source of a text thread
 * dump passes through (AttachAPI=jcmd, Management agent, internal).
 *
 * What it does per dump request:
 *  1. writes a BEFORE audit line to the JVM's own stderr: monotonic
 *     timestamp, request source (Internal / AttachAPI / MBean), sequence
 *     number, and the application context string passed via
 *     -agentpath:...=ctx=<string>
 *  2. forwards to the original — the dump bytes that reach jcmd are
 *     byte-for-byte the stock format (good-karma: never remove anything)
 *  3. writes an AFTER audit line with wall-clock latency
 *  4. maintains counters (requests, total/max latency) exposed to the
 *     application through registerNatives on the Demo class — the same
 *     bridge a real deployment would wire to JMX/metrics
 *
 * Why not JavaThread::print_on?  In JDK 25 the per-thread text is
 * formatted entirely by static helpers (Threads::print_on /
 * ThreadsSMRSupport) inside the VM_PrintThreads safepoint op;
 * JavaThread::print_on is NEVER reached by Thread.print (verified
 * experimentally: patched slot 26 stayed at 0 invocations across a full
 * JVM lifetime including two Thread.print dumps).  Empirical research
 * result, documented here and in README.
 *
 * Hot-path discipline: no malloc, no JVM locks, fprintf to stderr only.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🙂 Good-karma observability (annotations only, content intact)
 */

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>
#include <time.h>

#include "hotpatch/hotpatch.h"
#include "slots.h"

// DCmdSource is a plain enum → int-sized in the ABI.
using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext      g_ctx;
static execute_fn_t          g_orig = nullptr;

static std::atomic<uint64_t> g_requests{0};
static std::atomic<uint64_t> g_total_ms{0};
static std::atomic<uint64_t> g_max_ms{0};
static char                  g_context[64] = "unset";

static uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

// mirror of services/diagnosticFramework.hpp DCmdSource bitmask
static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
    }
}

// ── replacement ──────────────────────────────────────────────────────────────

static void replacement_execute(void* self, int source, void* thread) {
    uint64_t seq   = g_requests.fetch_add(1, std::memory_order_relaxed) + 1;
    uint64_t start = now_ms();
    fprintf(stderr,
            "[thread-dump-annotator] thread dump requested seq=%llu"
            " source=%s(%d) ctx=%s t=%llums\n",
            (unsigned long long)seq, source_name(source), source,
            g_context, (unsigned long long)start);

    g_orig(self, source, thread);   // stock dump, unchanged bytes

    uint64_t elapsed = now_ms() - start;
    g_total_ms.fetch_add(elapsed, std::memory_order_relaxed);
    uint64_t prev_max = g_max_ms.load(std::memory_order_relaxed);
    while (elapsed > prev_max &&
           !g_max_ms.compare_exchange_weak(prev_max, elapsed)) {}
    fprintf(stderr,
            "[thread-dump-annotator] dump #%llu finished in %llums ctx=%s\n",
            (unsigned long long)seq, (unsigned long long)elapsed, g_context);
}

// ── native bridge (Demo.<natives>) ───────────────────────────────────────────

static jlong JNICALL n_dump_requests(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_requests.load(std::memory_order_relaxed);
}
static jlong JNICALL n_total_latency_ms(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_total_ms.load(std::memory_order_relaxed);
}
static jlong JNICALL n_max_latency_ms(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_max_ms.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("dumpRequests"),   const_cast<char*>("()J"), (void*)n_dump_requests    },
    { const_cast<char*>("totalLatencyMs"), const_cast<char*>("()J"), (void*)n_total_latency_ms },
    { const_cast<char*>("maxLatencyMs"),   const_cast<char*>("()J"), (void*)n_max_latency_ms   },
};

// ── agent ────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    // ctx=<string> option (max 63 chars)
    if (options) {
        const char* p = strstr(options, "ctx=");
        if (p) {
            p += 4;
            size_t len = strcspn(p, ",");
            if (len >= sizeof(g_context)) len = sizeof(g_context) - 1;
            memcpy(g_context, p, len);
            g_context[len] = '\0';
        }
    }
    if (strcmp(g_context, "unset") == 0)
        snprintf(g_context, sizeof(g_context), "app=demo");

    jint rc = g_ctx.init(vm, options, "thread-dump-annotator")
        .patch<execute_fn_t>(hp::slots::THREADDUMP_DCMD_EXECUTE, replacement_execute)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("thread-dump-annotator: patch reverted on VMDeath (%llu dumps annotated)",
                    (unsigned long long)g_requests.load());
        })
        .commit();
    if (rc == JNI_OK) g_orig = (execute_fn_t)g_ctx.patches_[0].orig_fn;
    return rc;
}
