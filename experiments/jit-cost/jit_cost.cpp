/*
 * jit-cost — profiles JIT compilation cost.
 *
 * Patches the compile_method vtable slot of BOTH the C1 compiler (Compiler,
 * __ZTV8Compiler) and the C2 compiler (C2Compiler, __ZTV10C2Compiler), so all
 * tiers are covered.  Each compilation is timed (wall clock); a fixed-size
 * top-N table of the slowest compiles is kept, and an aggregated report —
 * total count/time per tier plus the slowest methods — is printed at VMDeath.
 *
 * Distinct from jit-logger (experiments/jit-logger): that agent hooks C2 only
 * and streams every compilation as it happens.  jit-cost hooks C1+C2, measures
 * per-compile latency, and reports a ranked "most expensive methods to JIT"
 * summary instead of a per-event stream.
 *
 * Method names are captured at record time: ciMethod::print_short_name is
 * directed at a stringStream constructed over a stack buffer, so the top-N
 * table holds plain C strings and never dereferences a freed ciMethod.
 * compile_method runs on the CompilerThread in a normal (non-safepoint, no
 * Heap_lock) state — the JVM itself allocates and prints freely there — so
 * this is rule-8-safe.  A mutex serializes the top-N table.
 *
 * Options: quiet | verbose, top=<n> (1..64, default 10), min_ms=<n> (only
 * compiles >= n ms enter the slow table and the verbose live stream; default 0).
 * Invalid top=/min_ms= values are reported and the default is kept.  The
 * aggregate report is always printed (also under quiet).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <jvmti.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <pthread.h>

// stringStream::stringStream(char* buf, size_t size) — constructs in-place over
// a caller buffer; used to render a method name into a plain C string.
HP_MANGLE(stringstream_ctor, "__ZN12stringStreamC2EPcm");

// ── opaque CI types ──────────────────────────────────────────────────────────
struct ciEnv;
struct ciMethod;
struct DirectiveSet;

using compile_method_fn_t = void (*)(void*, ciEnv*, ciMethod*, int, bool, DirectiveSet*);
// ciMethod::print_short_name(outputStream*)
using print_short_name_fn_t = void (*)(ciMethod*, void* stream);
// stringStream::stringStream(char* buf, size_t size) — placement ctor.
using stringstream_ctor_fn_t = void (*)(void* self, char* buf, size_t size);

// ── config ───────────────────────────────────────────────────────────────────
static constexpr int kMaxTop = 64;
static int g_top_n = 10;
static uint64_t g_min_ns = 0; // min_ms option, converted to ns

// ── top-N slowest table ──────────────────────────────────────────────────────
struct SlowEntry {
    uint64_t ns;
    char tier;      // '1' or '2'
    char name[160]; // rendered short name, plain C string (no ciMethod deref)
};
static SlowEntry g_top[kMaxTop];
static int g_top_count = 0; // entries actually populated (<= g_top_n)
static pthread_mutex_t g_top_lock = PTHREAD_MUTEX_INITIALIZER;

// ── aggregate counters ───────────────────────────────────────────────────────
static std::atomic<uint64_t> g_count{0};
static std::atomic<uint64_t> g_total_ns{0};
static std::atomic<uint64_t> g_c1_count{0}, g_c1_ns{0};
static std::atomic<uint64_t> g_c2_count{0}, g_c2_ns{0};

static hp::AgentContext g_ctx("jit-cost");
static compile_method_fn_t g_orig_c1 = nullptr;
static compile_method_fn_t g_orig_c2 = nullptr;
static print_short_name_fn_t g_print_short_name = nullptr;
static stringstream_ctor_fn_t g_ss_ctor = nullptr;

static uint64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// Render the method's short name into out (capacity cap).  Runs on the
// CompilerThread; falls back to "<unknown>" if the JVM symbols are missing.
static void render_name(ciMethod* m, char* out, size_t cap) {
    out[0] = '\0';
    if (!g_print_short_name || !g_ss_ctor || !m) {
        snprintf(out, cap, "<unknown>");
        return;
    }
    // stringStream over a stack char buffer; object storage is opaque, give it
    // generous alignment/size (verified safe: construction only sets our buffer
    // as the output target).
    alignas(16) unsigned char objmem[1024];
    char buf[256];
    buf[0] = '\0';
    g_ss_ctor(objmem, buf, sizeof(buf));
    g_print_short_name(m, objmem);
    // print_short_name emits a leading space (" com.foo.Bar::baz"); strip it.
    const char* s = buf;
    while (*s == ' ')
        s++;
    snprintf(out, cap, "%s", s);
}

// Insert (ns, tier, name) into the top-N table, sorted descending by ns.
static void record_slow(uint64_t ns, char tier, ciMethod* m) {
    if (ns < g_min_ns) return;
    pthread_mutex_lock(&g_top_lock);
    int cap = g_top_n;
    int pos = -1;
    for (int i = 0; i < g_top_count && i < cap; i++) {
        if (ns > g_top[i].ns) {
            pos = i;
            break;
        }
    }
    if (pos == -1 && g_top_count < cap) pos = g_top_count; // append if room
    if (pos >= 0 && pos < cap) {
        int last = (g_top_count < cap) ? g_top_count : cap - 1;
        for (int i = last; i > pos; i--)
            g_top[i] = g_top[i - 1];
        g_top[pos].ns = ns;
        g_top[pos].tier = tier;
        render_name(m, g_top[pos].name, sizeof(g_top[pos].name));
        if (g_top_count < cap) g_top_count++;
    }
    pthread_mutex_unlock(&g_top_lock);
}

// Shared body for both tiers.  tier is '1' (C1) or '2' (C2).
static inline void compile_body(void* self, ciEnv* env, ciMethod* target, int bci, bool install,
                                DirectiveSet* dir, compile_method_fn_t orig, char tier) {
    uint64_t t0 = now_ns();
    orig(self, env, target, bci, install, dir);
    uint64_t dt = now_ns() - t0;

    g_count.fetch_add(1, std::memory_order_relaxed);
    g_total_ns.fetch_add(dt, std::memory_order_relaxed);
    if (tier == '1') {
        g_c1_count.fetch_add(1, std::memory_order_relaxed);
        g_c1_ns.fetch_add(dt, std::memory_order_relaxed);
    } else {
        g_c2_count.fetch_add(1, std::memory_order_relaxed);
        g_c2_ns.fetch_add(dt, std::memory_order_relaxed);
    }

    // Verbose live stream for slow compiles.
    if (hp::g_log_level >= 2 && g_min_ns > 0 && dt >= g_min_ns) {
        char nm[160];
        render_name(target, nm, sizeof(nm));
        HP_INFO("[jit-cost] slow compile %.2f ms  C%c  %s", dt / 1e6, tier, nm);
    }
    record_slow(dt, tier, target);
}

static void hook_c1(void* self, ciEnv* env, ciMethod* target, int bci, bool install,
                    DirectiveSet* dir) {
    compile_body(self, env, target, bci, install, dir, g_orig_c1, '1');
}
static void hook_c2(void* self, ciEnv* env, ciMethod* target, int bci, bool install,
                    DirectiveSet* dir) {
    compile_body(self, env, target, bci, install, dir, g_orig_c2, '2');
}

// ── options ──────────────────────────────────────────────────────────────────
// Strict decimal parse of [begin, end): the whole range must be digits (an
// optional leading '-' is parsed so negatives can be rejected by the caller).
static bool parse_long(const char* begin, const char* end, long* out) {
    char* num_end = nullptr;
    long v = strtol(begin, &num_end, 10);
    if (num_end == begin || num_end != end) return false;
    *out = v;
    return true;
}

static void parse_options(const char* options) {
    if (!options) return;
    const char* p = options;
    while (*p) {
        while (*p == ' ' || *p == ',')
            p++;
        const char* end = p;
        while (*end && *end != ',' && *end != ' ')
            end++;
        size_t len = (size_t)(end - p);
        long v = 0;
        if (len >= 4 && strncmp(p, "top=", 4) == 0) {
            if (parse_long(p + 4, end, &v) && v >= 1 && v <= kMaxTop)
                g_top_n = (int)v;
            else
                HP_ERR("jit-cost: invalid top='%.*s' (1..%d), keeping %d", (int)(len - 4), p + 4,
                       kMaxTop, g_top_n);
        } else if (len >= 7 && strncmp(p, "min_ms=", 7) == 0) {
            if (parse_long(p + 7, end, &v) && v >= 0)
                g_min_ns = (uint64_t)v * 1000000ull;
            else
                HP_ERR("jit-cost: invalid min_ms='%.*s' (>= 0), keeping %llu", (int)(len - 7),
                       p + 7, (unsigned long long)(g_min_ns / 1000000ull));
        }
        p = end;
    }
}

// ── report ───────────────────────────────────────────────────────────────────
static void print_report() {
    uint64_t n = g_count.load();
    double total_ms = g_total_ns.load() / 1e6;
    fprintf(stderr,
            "[jit-cost] %llu compilations, %.1f ms total "
            "(C1=%llu/%.1fms C2=%llu/%.1fms)\n",
            (unsigned long long)n, total_ms, (unsigned long long)g_c1_count.load(),
            g_c1_ns.load() / 1e6, (unsigned long long)g_c2_count.load(), g_c2_ns.load() / 1e6);
    pthread_mutex_lock(&g_top_lock);
    if (g_top_count > 0) {
        fprintf(stderr, "[jit-cost] slowest compiles:\n");
        for (int i = 0; i < g_top_count; i++) {
            fprintf(stderr, "[jit-cost]   %2d. %7.2f ms  C%c  %s\n", i + 1, g_top[i].ns / 1e6,
                    g_top[i].tier, g_top[i].name);
        }
    }
    pthread_mutex_unlock(&g_top_lock);
}

// ── lifecycle ────────────────────────────────────────────────────────────────
static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    if (g_cleaned.exchange(true)) return;
    print_report();
    g_ctx.shutdown();
    HP_INFO("jit-cost: patches reverted");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    parse_options(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("jit-cost: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    g_print_short_name = (print_short_name_fn_t)hp::find_fn_by_demangled(
        HP_FN_ARGS(ciMethod, print_short_name, outputStream*));
    g_ss_ctor = (stringstream_ctor_fn_t)hp::find_symbol_quiet("libjvm", stringstream_ctor);
    if (!g_print_short_name || !g_ss_ctor)
        HP_ERR("jit-cost: name rendering unavailable (print_short_name/stringStream) — "
               "names will show as <unknown>");

    // Patch C1 then C2.  If a compiler is absent (e.g. a client-only build) we
    // still report the tier that patched.  Check each patch's own state:
    // g_ctx.ok() is sticky, so after a failed C1 patch it would also report
    // the (successful) C2 patch as failed.
    int patched = 0;
    auto& c1 = g_ctx.patch_vtable<compile_method_fn_t>(C1_COMPILE_METHOD, hook_c1);
    if (c1.is_active()) {
        g_orig_c1 = c1.orig;
        patched++;
        HP_INFO("jit-cost: patched Compiler::compile_method (C1)");
    } else {
        HP_ERR("jit-cost: Compiler::compile_method (C1) patch failed");
    }
    auto& c2 = g_ctx.patch_vtable<compile_method_fn_t>(C2_COMPILE_METHOD, hook_c2);
    if (c2.is_active()) {
        g_orig_c2 = c2.orig;
        patched++;
        HP_INFO("jit-cost: patched C2Compiler::compile_method (C2)");
    } else {
        HP_ERR("jit-cost: C2Compiler::compile_method (C2) patch failed");
    }
    if (patched == 0) {
        HP_ERR("jit-cost: no compiler vtable patched — agent inert");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "jit-cost", cbs, {JVMTI_EVENT_VM_DEATH})) {
        g_ctx.shutdown(); // no VMDeath callback will ever run to undo the patches
        return JNI_ERR;
    }
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
