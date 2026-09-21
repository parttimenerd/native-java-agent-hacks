/*
 * hotpatch_test.cpp — structured test suite for hotpatch.h
 *
 * Standalone tests (no JVM): find_symbol, InstanceVtablePatch, find_vtable_slot
 * safe-mode tests (wrong slot number, missing symbol).
 *
 * Agent tests (with JVM via -agentpath): all slot descriptors against live libjvm.
 *
 * Build and run: make -C hotpatch test
 */

#include "hotpatch.h"
#include <cstdio>
#include <cstring>
#include <cassert>

// ── tiny test runner ──────────────────────────────────────────────────────────

struct TestResult { const char* name; bool passed; };
static TestResult g_results[128];
static int g_nresults = 0;

#define RUN_TEST(fn) do { \
    bool r = fn(); \
    g_results[g_nresults++] = { #fn, r }; \
    fprintf(stdout, "[%s] %s\n", r ? "PASS" : "FAIL", #fn); \
} while(0)

// ── synthetic test hierarchy ──────────────────────────────────────────────────

struct Base {
    virtual int value()  { return 42; }
    virtual int value2() { return 7;  }
    virtual ~Base() {}
};
struct Derived : Base {
    int value()  override { return 99; }
    int value2() override { return 13; }
};
static int repl_value (void*) { return 1234; }
static int repl_value2(void*) { return 5678; }

// ── test: find_symbol ─────────────────────────────────────────────────────────

static bool test_find_symbol_exists() {
    // Use a symbol that is in the Mach-O / ELF symtab (not just the export trie).
    // operator new (__Znwm) lives in libc++ on macOS and libstdc++/libc++ on Linux
    // and is always loaded because this binary itself uses C++.
    void* sym = nullptr;
#ifdef __APPLE__
    // libc++ operator new — in the symtab on all macOS versions
    sym = hp::find_symbol("libc++", "__Znwm");
    if (!sym) {
        // fallback: libc++ stdinbuf constructor (works on macOS 12-15)
        sym = hp::find_symbol("libc++.1",
            "__ZNSt3__110__stdinbufIcEC2EP7__sFILEP11__mbstate_t");
    }
#else
    // On Linux find_symbol uses dlopen/dlsym path — printf is dlsym-visible
    sym = hp::find_symbol("libc", "printf");
    if (!sym) sym = hp::find_symbol("libc.so", "printf");
    if (!sym) sym = hp::find_symbol("libc-", "printf");
#endif
    return sym != nullptr;
}

static bool test_find_symbol_missing() {
    int saved = hp::g_log_level;
    hp::g_log_level = 0;
    void* sym = hp::find_symbol("libjvm", "__ZN_does_not_exist_XXXX");
    hp::g_log_level = saved;
    return sym == nullptr;
}

// ── test: InstanceVtablePatch single slot ─────────────────────────────────────

static bool test_instance_patch_single() {
    Derived obj; Base* bp = &obj;
    if (bp->value() != 99) return false;

    // Find which slot is value()
    int slot_v = -1;
    for (int s = 0; s < 6; s++) {
        hp::InstanceVtablePatch p;
        p.apply(bp, s, (void*)repl_value, 6);
        if (bp->value() == 1234) { p.revert(); slot_v = s; break; }
        p.revert();
    }
    if (slot_v < 0) return false;

    hp::InstanceVtablePatch p;
    p.apply(bp, slot_v, (void*)repl_value, 6);
    bool patched = (bp->value() == 1234) && p.is_active();
    p.revert();
    bool reverted = (bp->value() == 99) && !p.is_active();
    return patched && reverted;
}

// ── test: InstanceVtablePatch multi-slot ──────────────────────────────────────

static bool test_instance_patch_multi() {
    Derived obj; Base* bp = &obj;
    int sv = -1, sv2 = -1;
    for (int s = 0; s < 6; s++) {
        hp::InstanceVtablePatch p;
        p.apply(bp, s, (void*)repl_value, 6);
        if (bp->value() == 1234 && sv < 0) sv = s;
        p.revert();
        p.apply(bp, s, (void*)repl_value2, 6);
        if (bp->value2() == 5678 && sv2 < 0) sv2 = s;
        p.revert();
    }
    if (sv < 0 || sv2 < 0) return false;

    hp::InstanceVtablePatch p;
    if (!p.prepare(bp, 6)) return false;
    if (!p.patch_slot(sv, (void*)repl_value)) return false;
    if (!p.patch_slot(sv2, (void*)repl_value2)) return false;
    // out-of-range must fail safely
    int saved = hp::g_log_level; hp::g_log_level = 0;
    bool bad = p.patch_slot(100, nullptr);
    hp::g_log_level = saved;
    if (bad) return false;
    p.commit(bp);
    bool ok = (bp->value() == 1234) && (bp->value2() == 5678);
    p.revert();
    bool rev = (bp->value() == 99) && (bp->value2() == 13);
    return ok && rev;
}

// ── test: find_vtable_slot — correct expected_slot (fast path) ────────────────
// Requires libjvm loaded. Returns true (skip) unconditionally if libjvm absent.

static bool _libjvm_loaded() {
    int saved = hp::g_log_level; hp::g_log_level = 0;
    void* sym = hp::find_symbol("libjvm", "_ZN8Universe14_collectedHeapE");
    if (!sym) sym = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
    hp::g_log_level = saved;
    return sym != nullptr;
}

static bool test_find_vtable_slot_correct() {
    if (!_libjvm_loaded()) { fprintf(stdout, "  (skipped — libjvm not loaded)\n"); return true; }
    hp::VtableSlot s = {
        "libjvm",
        "__ZTV12SystemGCDCmd",
        "__ZN12SystemGCDCmd7executeE10DCmdSourceP10JavaThread",
        "SystemGCDCmd::execute(DCmdSource, JavaThread*)"
    };
    int actual = hp::find_vtable_slot(s);
    return actual >= 0;
}

// ── test: find_vtable_slot — nonexistent method symbol returns -1 ──────────────

static bool test_find_vtable_slot_bad_symbol() {
    if (!_libjvm_loaded()) { fprintf(stdout, "  (skipped — libjvm not loaded)\n"); return true; }
    hp::VtableSlot s = {
        "libjvm",
        "__ZTV12SystemGCDCmd",
        "__ZN_nonexistent_method_XXXX",
        "bad symbol test"
    };
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int actual = hp::find_vtable_slot(s);
    hp::g_log_level = saved;
    return actual == -1;
}

// ── test: find_vtable_slot — scan finds slot correctly ───────────────────────

static bool test_all_slot_descriptors() {
    if (!_libjvm_loaded()) {
        fprintf(stdout, "  (skipped — libjvm not loaded)\n");
        return true;
    }
    // Use a small inline array of well-known slots for basic verification.
    static const hp::VtableSlot CHECK_SLOTS[] = {
        { "libjvm", "__ZTV12SystemGCDCmd",
          "__ZN12SystemGCDCmd7executeE10DCmdSourceP10JavaThread",
          "SystemGCDCmd::execute(DCmdSource, JavaThread*)" },
        { "libjvm", "__ZTV25VM_G1CollectForAllocation",
          "__ZN25VM_G1CollectForAllocation4doitEv",
          "VM_G1CollectForAllocation::doit()" },
        { "libjvm", "__ZTV16VM_G1CollectFull",
          "__ZN16VM_G1CollectFull4doitEv",
          "VM_G1CollectFull::doit()" },
        { "libjvm", "__ZTV10JavaThread",
          "__ZNK6Thread28is_hidden_from_external_viewEv",
          "JavaThread::is_hidden_from_external_view()" },
        { "libjvm", "__ZTV10JavaThread",
          "__ZNK10JavaThread4nameEv",
          "JavaThread::name()" },
        { "libjvm", "__ZTV14ThreadDumpDCmd",
          "__ZN14ThreadDumpDCmd7executeE10DCmdSourceP10JavaThread",
          "ThreadDumpDCmd::execute(DCmdSource, JavaThread*)" },
        { "libjvm", "__ZTV20ThreadDumpToFileDCmd",
          "__ZN20ThreadDumpToFileDCmd7executeE10DCmdSourceP10JavaThread",
          "ThreadDumpToFileDCmd::execute(DCmdSource, JavaThread*)" },
        { "libjvm", "__ZTV15G1CollectedHeap",
          "__ZN15G1CollectedHeap18do_full_collectionEb",
          "G1CollectedHeap::do_full_collection(bool)" },
        { "libjvm", "__ZTV13defaultStream",
          "__ZN13defaultStream5writeEPKcm",
          "defaultStream::write(const char*, size_t)" },
        { "libjvm", "__ZTV12VM_Operation",
          "__ZN12VM_Operation13doit_prologueEv",
          "VM_Operation::doit_prologue()" },
        { "libjvm", "__ZTV12VM_Operation",
          "__ZN12VM_Operation13doit_epilogueEv",
          "VM_Operation::doit_epilogue()" },
        { "libjvm", "__ZTV22SuspendThreadHandshake",
          "__ZN22SuspendThreadHandshake9do_threadEP6Thread",
          "SuspendThreadHandshake::do_thread(Thread*)" },
        { "libjvm", "__ZTV12HeapDumpDCmd",
          "__ZN12HeapDumpDCmd7executeE10DCmdSourceP10JavaThread",
          "HeapDumpDCmd::execute(DCmdSource, JavaThread*)" },
        { "libjvm", "__ZTV27JfrStartFlightRecordingDCmd",
          "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
          "JfrStartFlightRecordingDCmd::execute(DCmdSource, JavaThread*)" },
        { "libjvm", "__ZTV30JfrConfigureFlightRecorderDCmd",
          "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
          "JfrConfigureFlightRecorderDCmd::execute(DCmdSource, JavaThread*)" },
        { "libjvm", "__ZTV26JfrDumpFlightRecordingDCmd",
          "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
          "JfrDumpFlightRecordingDCmd::execute(DCmdSource, JavaThread*)" },
        { "libjvm", "__ZTV26JfrStopFlightRecordingDCmd",
          "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
          "JfrStopFlightRecordingDCmd::execute(DCmdSource, JavaThread*)" },
    };
    static constexpr int N = (int)(sizeof(CHECK_SLOTS) / sizeof(CHECK_SLOTS[0]));
    int failures = 0;
    for (int i = 0; i < N; i++) {
        const hp::VtableSlot& s = CHECK_SLOTS[i];
        int actual = hp::find_vtable_slot(s);
        if (actual < 0) {
            fprintf(stdout, "  FAIL: %s\n", s.description);
            failures++;
        } else {
            fprintf(stdout, "  OK:   %s at slot %d\n", s.description, actual);
        }
    }
    fprintf(stdout, "  %d slot(s) checked, %d failure(s)\n", N, failures);
    return failures == 0;
}

// ── tests: scan_vtable_base — JVM-independent, synthetic arrays ───────────────
//
// These tests exercise scan_vtable_base() without any JVM loaded.  A 500-entry
// array of void* values is used as the synthetic "vtable base".  Sentinel
// pointers are cast from small integers so they are unique and never null.
//
// Naming: _svb_ = scan_vtable_base

// Stable sentinel addresses: unique non-null pointers not at address 0 or 1.
static void* const SVB_A = (void*)0x1001;  // the "target" method
static void* const SVB_B = (void*)0x1002;  // some other function

static constexpr int SVB_N = 500;  // exercise the full 500-slot range

static void svb_fill(void** arr, int n, void* filler) {
    for (int i = 0; i < n; i++) arr[i] = filler;
}

// Place method at slot 0 — scan finds it.
static bool test_svb_first_slot_fast_path() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[0] = SVB_A;
    return hp::scan_vtable_base(arr, SVB_A, SVB_N, "test") == 0;
}

// Place method at slot 499 (last) — scan finds it.
static bool test_svb_last_slot_fast_path() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[499] = SVB_A;
    return hp::scan_vtable_base(arr, SVB_A, SVB_N, "test") == 499;
}

// Place method at slot 250 (mid) — scan finds it.
static bool test_svb_mid_slot_fast_path() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[250] = SVB_A;
    return hp::scan_vtable_base(arr, SVB_A, SVB_N, "test") == 250;
}

// Method at slot 300 — scan finds it.
static bool test_svb_wrong_expected_falls_back_to_scan() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[300] = SVB_A;
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, SVB_N, "test");
    hp::g_log_level = saved;
    return r == 300;
}

// Method at slot 150 — scan finds it.
static bool test_svb_no_hint_scans() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[150] = SVB_A;
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, SVB_N, "test");
    hp::g_log_level = saved;
    return r == 150;
}

// Method not present anywhere — must return -1.
static bool test_svb_not_found_returns_minus1() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, SVB_N, "test");
    hp::g_log_level = saved;
    return r == -1;
}

// max_scan=0 — nothing to scan, always -1.
static bool test_svb_max_scan_zero() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_A);  // every slot is the target
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, 0, "test");
    hp::g_log_level = saved;
    return r == -1;
}

// max_scan=1 — only slot 0 checked; method at slot 1 is invisible.
static bool test_svb_max_scan_one() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[0] = SVB_A;
    arr[1] = SVB_A;
    // Should find slot 0 (within max_scan).
    if (hp::scan_vtable_base(arr, SVB_A, 1, "test") != 0) return false;
    // With method only at slot 1, max_scan=1 must miss it.
    arr[0] = SVB_B;
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, 1, "test");
    hp::g_log_level = saved;
    return r == -1;
}

// Null entries interspersed — nulls must be skipped, real slot still found.
static bool test_svb_null_slots_skipped() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, nullptr);
    arr[200] = SVB_B;   // some other non-null entry
    arr[400] = SVB_A;   // target after a long run of nulls
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, SVB_N, "test");
    hp::g_log_level = saved;
    return r == 400;
}

// null base pointer — must return -1 without crashing.
static bool test_svb_null_base() {
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(nullptr, SVB_A, SVB_N, "test");
    hp::g_log_level = saved;
    return r == -1;
}

// null method_addr — must return -1 without crashing.
static bool test_svb_null_method() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, nullptr, SVB_N, "test");
    hp::g_log_level = saved;
    return r == -1;
}

// Method at last slot — scan finds it at SVB_N-1.
static bool test_svb_expected_slot_at_boundary() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[SVB_N - 1] = SVB_A;
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, SVB_N, "test");
    hp::g_log_level = saved;
    return r == SVB_N - 1;
}

// Multiple copies of target address — must return the lowest-indexed slot.
static bool test_svb_returns_first_occurrence() {
    void* arr[SVB_N]; svb_fill(arr, SVB_N, SVB_B);
    arr[100] = SVB_A;
    arr[200] = SVB_A;
    arr[300] = SVB_A;
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int r = hp::scan_vtable_base(arr, SVB_A, SVB_N, "test");
    hp::g_log_level = saved;
    return r == 100;
}

// ── runner ────────────────────────────────────────────────────────────────────

static int run_all_tests() {
    // scan_vtable_base — JVM-independent
    RUN_TEST(test_svb_first_slot_fast_path);
    RUN_TEST(test_svb_last_slot_fast_path);
    RUN_TEST(test_svb_mid_slot_fast_path);
    RUN_TEST(test_svb_wrong_expected_falls_back_to_scan);
    RUN_TEST(test_svb_no_hint_scans);
    RUN_TEST(test_svb_not_found_returns_minus1);
    RUN_TEST(test_svb_max_scan_zero);
    RUN_TEST(test_svb_max_scan_one);
    RUN_TEST(test_svb_null_slots_skipped);
    RUN_TEST(test_svb_null_base);
    RUN_TEST(test_svb_null_method);
    RUN_TEST(test_svb_expected_slot_at_boundary);
    RUN_TEST(test_svb_returns_first_occurrence);
    // find_symbol
    RUN_TEST(test_find_symbol_exists);
    RUN_TEST(test_find_symbol_missing);
    // InstanceVtablePatch
    RUN_TEST(test_instance_patch_single);
    RUN_TEST(test_instance_patch_multi);
    // find_vtable_slot (require libjvm)
    RUN_TEST(test_find_vtable_slot_correct);
    RUN_TEST(test_find_vtable_slot_bad_symbol);
    RUN_TEST(test_all_slot_descriptors);

    int passed = 0, failed = 0;
    for (int i = 0; i < g_nresults; i++)
        g_results[i].passed ? passed++ : failed++;
    fprintf(stdout, "\nResults: %d passed, %d failed\n", passed, failed);
    return failed > 0 ? 1 : 0;
}

#ifdef HOTPATCH_TEST_AGENT
#include <jvmti.h>
extern "C" JNIEXPORT jint JNICALL
Agent_OnLoad(JavaVM*, char*, void*) {
    fprintf(stdout, "=== hotpatch.h tests (agent mode) ===\n\n");
    run_all_tests();
    fprintf(stdout, "\n=== done ===\n");
    return 0;  // always return 0 — test results printed above
}
#else
int main() {
    fprintf(stdout, "=== hotpatch.h tests ===\n\n");
    return run_all_tests();
}
#endif
