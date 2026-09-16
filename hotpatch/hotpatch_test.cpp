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
#include "slot_descriptors.h"
#include <cstdio>
#include <cstring>
#include <cassert>

// ── tiny test runner ──────────────────────────────────────────────────────────

struct TestResult { const char* name; bool passed; };
static TestResult g_results[64];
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
    const hp::VtableSlot& s = hp::slots::SYSTEMGC_DCMD_EXECUTE;
    int actual = hp::find_vtable_slot(s);
    return actual >= 0;
}

// ── test: find_vtable_slot — wrong expected_slot triggers scan ────────────────

static bool test_find_vtable_slot_wrong_expected() {
    if (!_libjvm_loaded()) { fprintf(stdout, "  (skipped — libjvm not loaded)\n"); return true; }
    hp::VtableSlot s = hp::slots::SYSTEMGC_DCMD_EXECUTE;
    s.expected_slot = 99;  // deliberately wrong
    int actual = hp::find_vtable_slot(s);
    // Should still find the real slot (auto-recovery)
    return actual >= 0 && actual != 99;
}

// ── test: find_vtable_slot — nonexistent symbol returns -1 ───────────────────

static bool test_find_vtable_slot_bad_symbol() {
    if (!_libjvm_loaded()) { fprintf(stdout, "  (skipped — libjvm not loaded)\n"); return true; }
    hp::VtableSlot s = hp::slots::SYSTEMGC_DCMD_EXECUTE;
    s.method_sym = "__ZN_nonexistent_method_XXXX";
    int saved = hp::g_log_level; hp::g_log_level = 0;
    int actual = hp::find_vtable_slot(s);
    hp::g_log_level = saved;
    return actual == -1;
}

// ── test: all canonical slot descriptors ─────────────────────────────────────

static bool test_all_slot_descriptors() {
    if (!_libjvm_loaded()) {
        fprintf(stdout, "  (skipped — libjvm not loaded)\n");
        return true;
    }
    int failures = 0;
    for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
        const hp::VtableSlot& s = hp::slots::ALL_SLOTS[i];
        int actual = hp::find_vtable_slot(s);
        if (actual < 0) {
            fprintf(stdout, "  FAIL: %s\n", s.description);
            failures++;
        } else if (actual != s.expected_slot) {
            fprintf(stdout, "  WARN (auto-recovered): %s slot %d→%d\n",
                    s.description, s.expected_slot, actual);
        } else {
            fprintf(stdout, "  OK:   %s at slot %d\n", s.description, actual);
        }
    }
    fprintf(stdout, "  %d slot(s) checked, %d failure(s)\n",
            hp::slots::N_ALL_SLOTS, failures);
    return failures == 0;
}

// ── runner ────────────────────────────────────────────────────────────────────

static int run_all_tests() {
    RUN_TEST(test_find_symbol_exists);
    RUN_TEST(test_find_symbol_missing);
    RUN_TEST(test_instance_patch_single);
    RUN_TEST(test_instance_patch_multi);
    RUN_TEST(test_find_vtable_slot_correct);
    RUN_TEST(test_find_vtable_slot_wrong_expected);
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
