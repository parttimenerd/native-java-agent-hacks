/*
 * vtable_demo.cpp — self-contained demo of per-object vtable patching
 *
 * Shows what hp::InstanceVtablePatch does inside hello-patch, without any JVM:
 *
 *  - Every polymorphic C++ object starts with a vptr: a pointer to its class's
 *    vtable, a contiguous array of function pointers shared by all instances
 *    (usually in read-only memory / __DATA_CONST).
 *  - Itanium ABI: two words precede slot 0 — offset-to-top and the RTTI
 *    pointer — and the vptr points at slot 0, past them.
 *  - InstanceVtablePatch: for ONE object, malloc a private copy of the vtable
 *    (prefix included, so typeid keeps working), overwrite the slot we care
 *    about, then swap that object's vptr to the copy.  Other instances keep the
 *    original vtable.  Reverting swaps the vptr back.
 *
 * Build & run:  make build/vtable_demo && ./build/vtable_demo
 * Exits non-zero (without "PASS: vtable_demo") if any check fails.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <typeinfo>

// ── A simple class hierarchy ─────────────────────────────────────────────────

struct Animal {
    virtual const char* name() const = 0;  // slot 0
    virtual const char* sound() const = 0; // slot 1
    virtual ~Animal() = default;           // slots 2 and 3 (complete + deleting dtor)
};

struct Dog : Animal {
    const char* name() const override { return "Dog"; }
    const char* sound() const override { return "Woof"; }
};

static constexpr int ABI_PREFIX = 2;       // offset-to-top + RTTI, before slot 0
static constexpr int DOG_VTABLE_SLOTS = 4; // hotpatch.h sizes this from the vtable symbol
static constexpr int NAME_SLOT = 0;        // hotpatch.h finds this by demangled-name scan

using name_fn_t = const char* (*)(const Animal*);

// The object's vptr field is its first word.
static void** get_vptr(const Animal* obj) {
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn) — obj is always a live object
    return *reinterpret_cast<void** const*>(obj);
}
static void set_vptr(Animal* obj, void** vtable) {
    *reinterpret_cast<void***>(obj) = vtable;
}

// ── The replacement function ────────────────────────────────────────────────

static name_fn_t g_orig_name = nullptr; // saved original, for calling through

static const char* patched_name(const Animal* self) {
    // thread_local: name() could be called from several threads concurrently;
    // this avoids a data race without allocating.
    thread_local char buf[256];
    snprintf(buf, sizeof buf, "[patched] %s", g_orig_name(self));
    return buf;
}

// ── Main demo ───────────────────────────────────────────────────────────────

static bool g_ok = true;

// Print name()/sound() via virtual calls and compare with the expectation.
// noinline keeps the compiler from devirtualizing the calls (it would know
// the dynamic type is Dog and skip the vtable entirely).
static void __attribute__((noinline)) describe(const char* label, const Animal* obj,
                                               const char* want_name) {
    const char* name = obj->name();
    printf("[%-16s] name()='%s'  sound()='%s'\n", label, name, obj->sound());
    if (strcmp(name, want_name) != 0 || strcmp(obj->sound(), "Woof") != 0) {
        printf("  ^ expected name()='%s'\n", want_name);
        g_ok = false;
    }
}

int main() {
    Dog fido;
    Dog rex;
    // Base-class pointers so the calls are real virtual calls.
    Animal* pf = &fido;
    Animal* pr = &rex;

    puts("=== BEFORE PATCH ===");
    puts("    fido.vptr ──▶ Dog vtable (shared)   slot 0: name()  → Dog::name()");
    puts("                                        slot 1: sound() → Dog::sound()\n");
    describe("fido", pf, "Dog");
    describe("rex", pr, "Dog");

    // Step 1: remember the shared vtable and the original name() entry.
    void** orig_vtable = get_vptr(pf);
    g_orig_name = reinterpret_cast<name_fn_t>(orig_vtable[NAME_SLOT]);

    // Step 2: malloc a private copy, ABI prefix included.
    void** alloc = static_cast<void**>(malloc((ABI_PREFIX + DOG_VTABLE_SLOTS) * sizeof(void*)));
    if (!alloc) return 1;
    // char* arithmetic avoids GCC -Warray-bounds on the negative offset.
    const char* src = reinterpret_cast<const char*>(orig_vtable) - ABI_PREFIX * sizeof(void*);
    memcpy(alloc, src, (ABI_PREFIX + DOG_VTABLE_SLOTS) * sizeof(void*));
    void** fake_vtable = alloc + ABI_PREFIX;

    // Step 3: overwrite the target slot in the copy.
    fake_vtable[NAME_SLOT] = reinterpret_cast<void*>(patched_name);

    // Step 4: point fido (only) at the copy.
    set_vptr(pf, fake_vtable);

    puts("\n=== AFTER PATCH (fido only) ===");
    puts("    fido.vptr ──▶ private copy          slot 0: name()  → patched_name()");
    puts("                                        slot 1: sound() → Dog::sound() (copied)");
    puts("    rex.vptr  ──▶ Dog vtable (shared, unchanged)\n");
    describe("fido (patched)", pf, "[patched] Dog");
    describe("rex (unchanged)", pr, "Dog");
    bool rtti_ok = typeid(*pf) == typeid(Dog);
    printf("typeid(fido) is still Dog (RTTI word copied): %s\n", rtti_ok ? "yes" : "NO");
    g_ok = g_ok && rtti_ok;

    // Step 5: revert — restore fido's vptr, then free the copy.
    set_vptr(pf, orig_vtable);
    free(alloc);

    puts("\n=== AFTER REVERT ===");
    describe("fido (reverted)", pf, "Dog");
    describe("rex", pr, "Dog");

    puts(g_ok ? "\nPASS: vtable_demo" : "\nFAIL: vtable_demo");
    return g_ok ? 0 : 1;
}
