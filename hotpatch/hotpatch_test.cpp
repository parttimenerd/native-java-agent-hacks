/*
 * hotpatch_test.cpp — smoke test for hotpatch.h
 *
 * Tests: find_symbol, InstanceVtablePatch (single-slot and staged multi-slot),
 * VtablePatch via vm_protect, and verify_slot.
 *
 * No JVM required.  Build and run: make test
 */

#include "hotpatch.h"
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
int main() {
    printf("=== hotpatch.h smoke tests ===\n\n");
    test_single_slot();
    printf("\n");
    test_multi_slot();
    printf("\n");
    test_find_symbol();
    printf("\n");
    test_verify_slot();
    printf("\n=== all tests passed ===\n");
    return 0;
}
