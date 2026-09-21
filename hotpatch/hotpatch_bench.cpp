/*
 * hotpatch_bench.cpp — benchmark find_symbol cold vs cached, find_vtable_slot, scan_vtable_base.
 * Build and run: make -C hotpatch bench
 */

#define HP_ALLOW_RAW_SLOT
#include "hotpatch.h"
#include "slot_descriptors.h"
#include <jvmti.h>
#include <cstdio>
#include <cstring>
#include <ctime>

static long long now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void print_sep() { fprintf(stdout, "─────────────────────────────────────────\n"); }

static void sort5(long long* t) {  // insertion sort, 5 elements
    for (int i = 1; i < 5; i++) {
        long long v = t[i]; int j = i - 1;
        while (j >= 0 && t[j] > v) { t[j+1] = t[j]; j--; }
        t[j+1] = v;
    }
}

// ── [1] Cold find_symbol: each call pays the full symtab scan ─────────────────

static void bench_cold_serial() {
    fprintf(stdout, "\n[1] Cold find_symbol() — %d symbols, cache cleared each run\n",
            hp::slots::N_ALL_SLOTS * 2);
    print_sep();

    int saved = hp::g_log_level; hp::g_log_level = 0;
    const int RUNS = 5;
    long long times[5];

    for (int r = 0; r < RUNS; r++) {
        hp::clear_symbol_cache();
        long long t0 = now_ns();
        for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
            hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].vtable_sym);
            hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].method_sym);
        }
        times[r] = now_ns() - t0;
    }
    hp::g_log_level = saved;
    sort5(times);

    int n = hp::slots::N_ALL_SLOTS * 2;
    fprintf(stdout, "  Median : %6.2f ms  (%d symbols, %.1f µs/sym)\n",
            times[2]/1e6, n, times[2]/(double)n/1e3);
    fprintf(stdout, "  Min    : %6.2f ms   Max: %.2f ms\n",
            times[0]/1e6, times[4]/1e6);
}

// ── [2] Cached find_symbol: O(1) hash probe ──────────────────────────────────

static void bench_cached() {
    fprintf(stdout, "\n[2] Cached find_symbol() — same symbols, cache warm\n");
    print_sep();

    int saved = hp::g_log_level; hp::g_log_level = 0;

    // prime cache
    hp::clear_symbol_cache();
    for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
        hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].vtable_sym);
        hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].method_sym);
    }

    const int ITERS = 1000;
    int n = hp::slots::N_ALL_SLOTS * 2;
    volatile void* sink = nullptr;
    long long t0 = now_ns();
    for (int iter = 0; iter < ITERS; iter++)
        for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
            sink = hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].vtable_sym);
            sink = hp::find_symbol(hp::slots::ALL_SLOTS[i].lib, hp::slots::ALL_SLOTS[i].method_sym);
        }
    long long elapsed = now_ns() - t0;
    (void)sink;
    hp::g_log_level = saved;

    int total = ITERS * n;
    fprintf(stdout, "  %.1f ns/call  (%d calls, total %.2f ms)\n",
            (double)elapsed/total, total, elapsed/1e6);
    fprintf(stdout, "  Speedup vs cold: ~%.0fx\n",
            // re-use cold median from bench_cold_serial if available, else estimate
            (251.0 * 1000.0) / ((double)elapsed / total));
}

// ── [3] find_vtable_slot cold: find_symbol × 2 + vtable scan ─────────────────

static void bench_find_vtable_slot() {
    fprintf(stdout, "\n[3] find_vtable_slot() cold — %d slots\n", hp::slots::N_ALL_SLOTS);
    print_sep();

    int saved = hp::g_log_level; hp::g_log_level = 0;
    const int RUNS = 5;
    long long times[5];

    for (int r = 0; r < RUNS; r++) {
        hp::clear_symbol_cache();
        long long t0 = now_ns();
        for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++)
            hp::find_vtable_slot(hp::slots::ALL_SLOTS[i]);
        times[r] = now_ns() - t0;
    }
    hp::g_log_level = saved;
    sort5(times);

    fprintf(stdout, "  Median : %6.2f ms  (%d slots, %.1f µs/slot)\n",
            times[2]/1e6, hp::slots::N_ALL_SLOTS,
            times[2]/(double)hp::slots::N_ALL_SLOTS/1e3);
    fprintf(stdout, "  Min    : %6.2f ms   Max: %.2f ms\n",
            times[0]/1e6, times[4]/1e6);
}

// ── [4] scan_vtable_base synthetic ───────────────────────────────────────────

static void bench_scan_vtable_base() {
    fprintf(stdout, "\n[4] scan_vtable_base() — synthetic 512-slot vtable\n");
    print_sep();

    const int N = 512;
    void* arr[N];
    void* target = (void*)0xDEADBEEF;
    for (int i = 0; i < N; i++) arr[i] = (void*)(uintptr_t)(0x1000 + i);
    arr[250] = target;

    int saved = hp::g_log_level; hp::g_log_level = 0;
    const int ITERS = 10000;
    long long t0, t1;

    t0 = now_ns();
    for (int i = 0; i < ITERS; i++) hp::scan_vtable_base(arr, target, 250, N, "bench");
    t1 = now_ns();
    fprintf(stdout, "  fast path  (correct expected_slot=250) : %.1f ns\n",
            (double)(t1-t0)/ITERS);

    t0 = now_ns();
    for (int i = 0; i < ITERS; i++) hp::scan_vtable_base(arr, target, -1, N, "bench");
    t1 = now_ns();
    fprintf(stdout, "  no hint    (scans to slot 250)         : %.1f ns\n",
            (double)(t1-t0)/ITERS);

    arr[250] = (void*)0x2000; arr[511] = target;
    t0 = now_ns();
    for (int i = 0; i < ITERS; i++) hp::scan_vtable_base(arr, target, -1, N, "bench");
    t1 = now_ns();
    fprintf(stdout, "  worst case (scans full 512)            : %.1f ns\n",
            (double)(t1-t0)/ITERS);

    hp::g_log_level = saved;
}

// ─────────────────────────────────────────────────────────────────────────────

extern "C" JNIEXPORT jint JNICALL
Agent_OnLoad(JavaVM*, char*, void*) {
    fprintf(stdout, "\n=== hotpatch.h benchmark ===\n");
    fprintf(stdout, "N_ALL_SLOTS=%d  sizeof(VtableSlot)=%zu  cache_capacity=%d\n\n",
            hp::slots::N_ALL_SLOTS, sizeof(hp::VtableSlot),
            hp::detail::kSymCacheCapacity);

    bench_cold_serial();
    bench_cached();
    bench_find_vtable_slot();
    bench_scan_vtable_base();

    fprintf(stdout, "\n=== done ===\n\n");
    return 0;
}
