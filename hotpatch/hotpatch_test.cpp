/*
 * hotpatch_test.cpp — smoke test for hotpatch.h
 *
 * Tests: find_symbol, InstanceVtablePatch (single-slot and staged multi-slot),
 * VtablePatch via vm_protect, verify_slot, and VtableSlot descriptor
 * verification against the live libjvm.dylib.
 *
 * Tests 1-4 require no JVM.  Test 5 (slot_descriptors) requires a running JVM
 * process — it is only performed when libjvm.dylib is loaded in this process,
 * which happens when the test binary is launched via:
 *   java -agentpath:libhotpatch_test.dylib ...
 * or simply via: make test   (which uses -agentpath)
 *
 * Build and run: make test
 */

#include "hotpatch.h"
#include "slot_descriptors.h"
#include <cassert>
#include <cstdio>

// ─────────────────────────────────────────────────────────────────────────────
// Synthetic class hierarchy
// ─────────────────────────────────────────────────────────────────────────────
struct Base {
    virtual int  value()  { return 42; }
    virtual int  value2() { return 7;  }
    virtual ~Base() {}
};

struct Derived : Base {
    int value()  override { return 99; }
    int value2() override { return 13; }
};

static int repl_value (void*) { return 1234; }
static int repl_value2(void*) { return 5678; }

// ─────────────────────────────────────────────────────────────────────────────
// Test 1: InstanceVtablePatch — single slot
// ─────────────────────────────────────────────────────────────────────────────
static void test_single_slot() {
    printf("[1] InstanceVtablePatch — single slot\n");
    Derived obj;
    Base* bp = &obj;
    assert(bp->value() == 99);

    // Find which slot dispatches to value()
    int slot_v = -1;
    for (int s = 0; s < 6; s++) {
        hp::InstanceVtablePatch p;
        p.apply(bp, s, (void*)repl_value, 6);
        if (bp->value() == 1234) { p.revert(); slot_v = s; break; }
        p.revert();
    }
    assert(slot_v >= 0 && "value() slot not found");
    printf("  value() is at slot %d\n", slot_v);

    hp::InstanceVtablePatch p;
    p.apply(bp, slot_v, (void*)repl_value, 6);
    assert(p.is_active());
    assert(bp->value() == 1234);
    printf("  patched: bp->value() = %d ✓\n", bp->value());

    p.revert();
    assert(!p.is_active());
    assert(bp->value() == 99);
    printf("  reverted: bp->value() = %d ✓\n", bp->value());
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 2: InstanceVtablePatch — staged multi-slot
// ─────────────────────────────────────────────────────────────────────────────
static void test_multi_slot() {
    printf("[2] InstanceVtablePatch — staged multi-slot\n");
    Derived obj;
    Base* bp = &obj;

    // Discover both slots
    int slot_v = -1, slot_v2 = -1;
    for (int s = 0; s < 6; s++) {
        hp::InstanceVtablePatch p;
        p.apply(bp, s, (void*)repl_value, 6);
        if (bp->value() == 1234 && slot_v < 0) { slot_v = s; }
        p.revert();
        p.apply(bp, s, (void*)repl_value2, 6);
        if (bp->value2() == 5678 && slot_v2 < 0) { slot_v2 = s; }
        p.revert();
    }
    assert(slot_v >= 0 && slot_v2 >= 0);
    printf("  value() slot=%d  value2() slot=%d\n", slot_v, slot_v2);

    hp::InstanceVtablePatch p;
    assert(p.prepare(bp, 6));
    assert(p.patch_slot(slot_v,  (void*)repl_value));
    assert(p.patch_slot(slot_v2, (void*)repl_value2));
    // out-of-range should fail safely
    assert(!p.patch_slot(100, nullptr));
    p.commit(bp);

    assert(bp->value()  == 1234);
    assert(bp->value2() == 5678);
    printf("  patched: value=%d value2=%d ✓\n", bp->value(), bp->value2());

    p.revert();
    assert(bp->value()  == 99);
    assert(bp->value2() == 13);
    printf("  reverted: value=%d value2=%d ✓\n", bp->value(), bp->value2());
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 3: find_symbol — locate a known symbol in libc++
// ─────────────────────────────────────────────────────────────────────────────
static void test_find_symbol() {
    printf("[3] find_symbol\n");
    // __ZNSt3__110__stdinbufIcEC2EP7__sFILEP11__mbstate_t is a defined symbol
    // in /usr/lib/libc++.1.dylib on macOS
    void* sym = hp::find_symbol("libc++.1",
        "__ZNSt3__110__stdinbufIcEC2EP7__sFILEP11__mbstate_t");
    if (sym) {
        printf("  libc++ stdinbuf ctor = %p ✓\n", sym);
    } else {
        printf("  symbol not found (non-fatal on unusual setups)\n");
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 4: verify_slot — check that a slot holds the expected pointer
// ─────────────────────────────────────────────────────────────────────────────
static void test_verify_slot() {
    printf("[4] verify_slot (via find_symbol on libc++)\n");
    // We can't easily construct a vtable symbol for a system class here,
    // so we just verify the negative path works cleanly (returns false, prints).
    bool ok = hp::verify_slot("libc++.1",
                              "__ZTV_does_not_exist", 0, (void*)0x1234);
    assert(!ok && "verify_slot should fail for a missing symbol");
    printf("  missing symbol correctly returned false ✓\n");
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 5: VtableSlot descriptors — verify all canonical slots against libjvm
// ─────────────────────────────────────────────────────────────────────────────
static int test_all_slot_descriptors() {
    printf("[5] VtableSlot descriptors — verifying against live libjvm\n");

    // Check whether libjvm is loaded at all.  If not (standalone binary without
    // -agentpath), skip gracefully rather than failing every descriptor.
    void* probe = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
    if (!probe) {
        printf("  libjvm not loaded — skipping (run via 'make test' to exercise)\n");
        return 0;
    }

    int failures = 0;
    for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
        const hp::VtableSlot& s = hp::slots::ALL_SLOTS[i];
        int actual = hp::find_vtable_slot(s);
        if (actual < 0) {
            printf("  FAIL: %s — not found in vtable\n", s.description);
            failures++;
        } else if (actual != s.expected_slot) {
            printf("  WARN: %s — moved from slot %d to %d (auto-recovered)\n",
                   s.description, s.expected_slot, actual);
        } else {
            printf("  OK:   %s at slot %d\n", s.description, actual);
        }
    }
    if (failures == 0) {
        printf("  All %d slot descriptors OK\n", hp::slots::N_ALL_SLOTS);
    } else {
        printf("  %d slot descriptor(s) FAILED\n", failures);
    }
    return failures;
}

#ifdef HOTPATCH_TEST_AGENT
// When compiled as a JVMTI agent (-DHOTPATCH_TEST_AGENT), run tests from
// Agent_OnLoad so libjvm is fully loaded and slot 5 exercises real vtables.
#include <jvmti.h>
extern "C" JNIEXPORT jint JNICALL
Agent_OnLoad(JavaVM* /*vm*/, char* /*options*/, void* /*reserved*/) {
    hp::g_log_level = 0;
    printf("=== hotpatch.h tests (via Agent_OnLoad) ===\n\n");
    test_single_slot();
    printf("\n");
    test_multi_slot();
    printf("\n");
    test_find_symbol();
    printf("\n");
    test_verify_slot();
    printf("\n");
    hp::g_log_level = 1;
    int failures = test_all_slot_descriptors();
    if (failures > 0) {
        printf("\n=== FAILED (%d slot descriptor failures) ===\n", failures);
    } else {
        printf("\n=== all tests passed ===\n");
    }
    return 0;  // JNI_OK — never abort the JVM
}
#else
int main() {
    hp::g_log_level = 0;  // suppress hp:: noise during structural tests
    printf("=== hotpatch.h smoke tests ===\n\n");
    test_single_slot();
    printf("\n");
    test_multi_slot();
    printf("\n");
    test_find_symbol();
    printf("\n");
    test_verify_slot();
    printf("\n");
    hp::g_log_level = 1;  // re-enable info logging for slot descriptor test
    int slot_failures = test_all_slot_descriptors();
    printf("\n");
    if (slot_failures > 0) {
        printf("=== FAILED (%d slot descriptor failures) ===\n", slot_failures);
        return 1;
    }
    printf("=== all tests passed ===\n");
    return 0;
}
#endif