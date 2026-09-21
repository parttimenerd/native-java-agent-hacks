/*
 * hotpatch_bench.cpp — benchmark find_symbol + find_vtable_slot for 100 JVM symbols.
 *
 * Measures:
 *   1. find_symbol() cost per call (100 iterations over 27 unique symbols, repeated)
 *   2. scan_vtable_base fast path vs full scan (correct vs -1 expected_slot)
 *   3. find_vtable_slot() end-to-end (symbol lookup + vtable scan)
 *   4. Memory overhead: RSS before and after resolving all slots
 *
 * Build and run: make -C hotpatch bench
 */

#define HP_ALLOW_RAW_SLOT
#include "hotpatch.h"
#include "slot_descriptors.h"
#include <jvmti.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cstdlib>

#ifdef __APPLE__
#  include <mach/mach.h>
static size_t rss_bytes() {
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count);
    return (size_t)info.resident_size;
}
#else
static size_t rss_bytes() {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[128];
    size_t kb = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            sscanf(line + 6, "%zu", &kb);
            break;
        }
    }
    fclose(f);
    return kb * 1024;
}
#endif

// Nanoseconds since epoch (CLOCK_MONOTONIC).
static long long now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// ── helpers ───────────────────────────────────────────────────────────────────

static void print_sep() { fprintf(stdout, "─────────────────────────────────────────\n"); }

static void print_timing(const char* label, long long total_ns, int iters) {
    double per_us = (double)total_ns / iters / 1000.0;
    fprintf(stdout, "  %-50s  %6.1f µs  (%d iters, total %.1f ms)\n",
            label, per_us, iters, (double)total_ns / 1e6);
}

// ── benchmark 1: find_symbol ──────────────────────────────────────────────────

static void bench_find_symbol() {
    fprintf(stdout, "\n[1] find_symbol() — iterating over %d slots × N passes\n",
            hp::slots::N_ALL_SLOTS);
    print_sep();

    // Silence INFO/ERR output during bench
    int saved = hp::g_log_level;
    hp::g_log_level = 0;

    // Warm-up
    for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
        hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].vtable_sym);
        hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].method_sym);
    }

    // Each iteration resolves both vtable_sym + method_sym for every slot.
    // We repeat until we accumulate ≥100 total symbol-lookups.
    // N_ALL_SLOTS=27, 2 lookups each → 54 per pass; 2 passes = 108 lookups.
    const int target_lookups = 100;
    const int lookups_per_pass = hp::slots::N_ALL_SLOTS * 2;
    const int passes = (target_lookups + lookups_per_pass - 1) / lookups_per_pass;
    const int total_lookups = passes * lookups_per_pass;

    long long t0 = now_ns();
    for (int p = 0; p < passes; p++) {
        for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
            hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].vtable_sym);
            hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].method_sym);
        }
    }
    long long t1 = now_ns();

    hp::g_log_level = saved;
    print_timing("find_symbol (vtable + method sym per slot)", t1 - t0, total_lookups);
    fprintf(stdout, "  Total lookups: %d (%d passes × %d unique symbols)\n",
            total_lookups, passes, lookups_per_pass);
}

// ── benchmark 2: scan_vtable_base fast path vs full scan ─────────────────────

static void bench_scan_vtable_base() {
    fprintf(stdout, "\n[2] scan_vtable_base() — fast path vs full scan (synthetic 512-slot vtable)\n");
    print_sep();

    const int N = 512;
    void* arr[N];
    void* target = (void*)0xDEADBEEF;
    for (int i = 0; i < N; i++) arr[i] = (void*)(uintptr_t)(0x1000 + i);
    arr[250] = target;  // target at mid-table

    int saved = hp::g_log_level;
    hp::g_log_level = 0;
    const int ITERS = 100;

    // Fast path: expected_slot correct
    long long t0 = now_ns();
    for (int i = 0; i < ITERS; i++)
        hp::scan_vtable_base(arr, target, 250, N, "bench");
    long long t1 = now_ns();
    print_timing("fast path  (expected_slot=250, correct)", t1 - t0, ITERS);

    // Wrong hint: expected_slot=0, must scan to 250
    t0 = now_ns();
    for (int i = 0; i < ITERS; i++)
        hp::scan_vtable_base(arr, target, 0, N, "bench");
    t1 = now_ns();
    print_timing("wrong hint (expected_slot=0, scans to 250)", t1 - t0, ITERS);

    // No hint: expected_slot=-1, scan from 0 to 250
    t0 = now_ns();
    for (int i = 0; i < ITERS; i++)
        hp::scan_vtable_base(arr, target, -1, N, "bench");
    t1 = now_ns();
    print_timing("no hint    (expected_slot=-1, scans to 250)", t1 - t0, ITERS);

    // Worst case: target at slot 511
    arr[250] = (void*)(uintptr_t)0x2000;
    arr[511] = target;
    t0 = now_ns();
    for (int i = 0; i < ITERS; i++)
        hp::scan_vtable_base(arr, target, -1, N, "bench");
    t1 = now_ns();
    print_timing("worst case (expected_slot=-1, scans full 512)", t1 - t0, ITERS);

    hp::g_log_level = saved;
}

// ── benchmark 3: find_vtable_slot end-to-end ─────────────────────────────────

static void bench_find_vtable_slot() {
    fprintf(stdout, "\n[3] find_vtable_slot() — end-to-end (find_symbol + scan) × 100 slots\n");
    print_sep();

    int saved = hp::g_log_level;
    hp::g_log_level = 0;

    // Warm-up
    for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++)
        hp::find_vtable_slot(hp::slots::ALL_SLOTS[i]);

    // Repeat until ≥100 calls total
    const int target_calls = 100;
    const int n = hp::slots::N_ALL_SLOTS;
    const int passes = (target_calls + n - 1) / n;
    const int total_calls = passes * n;

    // With correct expected_slot (fast path)
    long long t0 = now_ns();
    for (int p = 0; p < passes; p++)
        for (int i = 0; i < n; i++)
            hp::find_vtable_slot(hp::slots::ALL_SLOTS[i]);
    long long t1 = now_ns();
    print_timing("with correct expected_slot (fast path)", t1 - t0, total_calls);

    // Force scan: set expected_slot=-1 on each
    t0 = now_ns();
    for (int p = 0; p < passes; p++) {
        for (int i = 0; i < n; i++) {
            hp::VtableSlot s = hp::slots::ALL_SLOTS[i];
            s.expected_slot = -1;
            hp::find_vtable_slot(s);
        }
    }
    t1 = now_ns();
    print_timing("with expected_slot=-1 (forced full scan)", t1 - t0, total_calls);

    hp::g_log_level = saved;
    fprintf(stdout, "  Total calls: %d (%d passes × %d unique slots)\n",
            total_calls, passes, n);
}

// ── benchmark 4: memory impact ────────────────────────────────────────────────

static void bench_memory() {
    fprintf(stdout, "\n[4] Memory overhead\n");
    print_sep();

    size_t rss_before = rss_bytes();

    // Resolve all slots (this is what agents do at startup)
    int saved = hp::g_log_level;
    hp::g_log_level = 0;
    volatile int sink = 0;
    for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++)
        sink += hp::find_vtable_slot(hp::slots::ALL_SLOTS[i]);
    hp::g_log_level = saved;
    (void)sink;

    size_t rss_after = rss_bytes();
    long diff = (long)rss_after - (long)rss_before;

    fprintf(stdout, "  RSS before resolving slots : %6zu KB\n", rss_before / 1024);
    fprintf(stdout, "  RSS after  resolving slots : %6zu KB\n", rss_after  / 1024);
    fprintf(stdout, "  Delta                      : %+6ld KB\n", diff / 1024);
    fprintf(stdout, "\n");
    fprintf(stdout, "  Per-slot overhead (VtableSlot struct size): %zu bytes\n",
            sizeof(hp::VtableSlot));
    fprintf(stdout, "  ALL_SLOTS[%d] array size                  : %zu bytes\n",
            hp::slots::N_ALL_SLOTS,
            sizeof(hp::VtableSlot) * hp::slots::N_ALL_SLOTS);
    fprintf(stdout, "  hotpatch.h adds no heap allocations during slot resolution.\n");
    fprintf(stdout, "  find_symbol() on macOS scans loaded dyld image list in-place.\n");
    fprintf(stdout, "  find_symbol() on Linux iterates phdr list in-place.\n");
    fprintf(stdout, "  No caching or allocation; every call re-scans.\n");
}

// ── agent entry ───────────────────────────────────────────────────────────────

extern "C" JNIEXPORT jint JNICALL
Agent_OnLoad(JavaVM*, char*, void*) {
    fprintf(stdout, "\n=== hotpatch.h benchmark ===\n");
    fprintf(stdout, "N_ALL_SLOTS = %d  |  sizeof(VtableSlot) = %zu bytes\n\n",
            hp::slots::N_ALL_SLOTS, sizeof(hp::VtableSlot));

    bench_find_symbol();
    bench_scan_vtable_base();
    bench_find_vtable_slot();
    bench_memory();

    fprintf(stdout, "=== done ===\n\n");
    return 0;
}
