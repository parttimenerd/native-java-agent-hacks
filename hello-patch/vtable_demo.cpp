/*
 * vtable_demo.cpp — self-contained demo of C++ vtable patching
 *
 * Shows exactly what hp::InstanceVtablePatch does, without any JVM.
 * Compile and run:
 *   clang++ -std=c++17 -O1 vtable_demo.cpp -o vtable_demo && ./vtable_demo
 *
 * Key concepts:
 *  - Every polymorphic C++ object starts with a vptr: a pointer to its vtable.
 *  - The vtable is a contiguous array of function pointers, shared across all
 *    instances of a class (usually in read-only memory / __DATA_CONST).
 *  - InstanceVtablePatch: for ONE object, malloc a private copy of the vtable,
 *    overwrite the slot we care about, then swap the object's vptr to point at
 *    the copy. All other instances keep the original vtable untouched.
 */

#include <cstdio>
#include <cstring>
#include <cstdlib>

// ── A simple class hierarchy to demonstrate vtable layout ──────────────────

struct Animal {
    virtual const char* name() const = 0;  // slot 0 (after RTTI overhead)
    virtual const char* sound() const = 0; // slot 1
    virtual ~Animal() = default;           // slot 2
};

struct Dog : Animal {
    const char* name() const override { return "Dog"; }
    const char* sound() const override { return "Woof"; }
};

// ── Helpers that read vptr directly (what InstanceVtablePatch does) ─────────

using name_fn_t = const char* (*)(const Animal*);
using sound_fn_t = const char* (*)(const Animal*);

// Get the raw vtable from an object (the vptr points past RTTI to the first slot)
static void** get_vptr(Animal* obj) {
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn) — obj is always a live object
    return *reinterpret_cast<void***>(obj);
}

// Count vtable entries until we hit nullptr or a recognizable sentinel.
// Real code (hotpatch.h) scans by demangled name — here we just use a small limit.
static constexpr int kVtableSlots = 5;

// ── Before/after print helper ───────────────────────────────────────────────

static void describe(const char* label, Animal* obj) {
    printf("[%s] name()='%s'  sound()='%s'\n", label, obj->name(), obj->sound());
}

// ── The replacement function ────────────────────────────────────────────────

// Saved original pointer so the replacement can call through.
static name_fn_t g_orig_name = nullptr;

static const char* patched_name(const Animal* self) {
    // thread_local: name() can be called from multiple threads concurrently.
    // This avoids a data race without allocating on the heap.
    thread_local char buf[256];
    const char* real = g_orig_name(self);
    snprintf(buf, sizeof buf, "[patched] %s", real);
    return buf;
}

// ── Main demo ───────────────────────────────────────────────────────────────

int main() {
    Dog fido;
    Dog rex;

    puts("=== BEFORE PATCH ===");
    printf("\n");

    printf("    Object layout of 'fido':\n");
    printf("    ┌─────────────────────────────────────────────────────┐\n");
    printf("    │  fido  (Dog object)                                 │\n");
    printf("    │  vptr ──────────────────────────────────────────────┼──▶  Dog vtable (shared)\n");
    printf("    └─────────────────────────────────────────────────────┘       slot 0: name()  → "
           "Dog::name()\n");
    printf("                                                                   slot 1: sound() → "
           "Dog::sound()\n");
    printf("\n");
    describe("fido", &fido);
    describe("rex ", &rex);
    printf("\n");

    // ── Step 1: Discover which slot is name() ────────────────────────────
    // Real code uses symbol scanning (find_vtable_slot). Here we know it's slot 0.
    void** orig_vtable = get_vptr(&fido);
    int name_slot = 0; // slot 0 = first virtual after RTTI (Animal::name)
    g_orig_name = reinterpret_cast<name_fn_t>(orig_vtable[name_slot]);

    // ── Step 2: Malloc a private vtable copy for 'fido' only ────────────
    void** fake_vtable = reinterpret_cast<void**>(malloc(kVtableSlots * sizeof(void*)));
    memcpy(fake_vtable, orig_vtable, kVtableSlots * sizeof(void*));

    // ── Step 3: Overwrite the target slot in the copy ────────────────────
    fake_vtable[name_slot] = reinterpret_cast<void*>(patched_name);

    // ── Step 4: Atomically swap fido's vptr to point at the fake vtable ──
    *reinterpret_cast<void***>(&fido) = fake_vtable;

    puts("=== AFTER PATCH (fido only) ===");
    printf("\n");
    printf("    Object layout after InstanceVtablePatch:\n");
    printf("    ┌─────────────────────────────────────────────────────┐\n");
    printf("    │  fido  (Dog object)                                 │\n");
    printf("    │  vptr ──────────────────────────────────────────────┼──▶  fake vtable (malloc'd "
           "copy)\n");
    printf("    └─────────────────────────────────────────────────────┘       slot 0: name()  → "
           "patched_name()\n");
    printf("                                                                   slot 1: sound() → "
           "Dog::sound() (unchanged)\n");
    printf("\n");
    printf("    'rex' vptr still points at the original Dog vtable — UNCHANGED.\n");
    printf("\n");
    describe("fido (patched)", &fido);
    describe("rex  (unchanged)", &rex);
    printf("\n");

    // ── Step 5: Revert — restore fido's vptr to the original vtable ──────
    *reinterpret_cast<void***>(&fido) = orig_vtable;
    free(fake_vtable);

    puts("=== AFTER REVERT ===");
    describe("fido (reverted)", &fido);
    describe("rex ", &rex);

    printf("\n");
    puts("Done. Both objects back to normal.");
    return 0;
}
