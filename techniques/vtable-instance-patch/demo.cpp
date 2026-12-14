/*
 * vtable-instance-patch — demonstrate patching ONE object's vtable so only
 * that instance sees the new behaviour while other instances are unaffected.
 *
 * Technique: allocate a private copy of the class vtable for a single object
 * and redirect its vptr to that copy.  Patch the copy's slot.  Other objects
 * still use the original shared vtable.
 *
 *   rex  ── vptr ──► shared Dog vtable        [speak → Dog::speak]
 *   fido ── vptr ──► fido's private copy      [speak → hook_speak ─► Dog::speak]
 *
 * The Itanium C++ ABI places two words BEFORE the first virtual function
 * pointer: vptr[-2] is the offset-to-top and vptr[-1] is the RTTI pointer.
 * Both are copied into the private table so typeid / dynamic_cast keep
 * working on the patched object (the demo checks typeid while patched).
 *
 * No page-protection changes are needed: the shared vtable is only READ, and
 * the private copy is ordinary heap memory holding function POINTERS (not
 * code), so it needs no executable permission.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <typeinfo>

// ── Target class ─────────────────────────────────────────────────────────────

struct Animal {
    virtual void speak() { printf("  Animal speaks\n"); }
    virtual ~Animal() = default;
};

struct Dog : Animal {
    void speak() override { printf("  Woof! (original)\n"); }
};

// ── Hook state ────────────────────────────────────────────────────────────────

static int g_hook_calls = 0;
using speak_fn = void (*)(Animal*);
static speak_fn g_original = nullptr;

static void hook_speak(Animal* self) {
    ++g_hook_calls;
    printf("  [HOOK] fido's private hook fires\n");
    g_original(self);
}

// ── Helpers ───────────────────────────────────────────────────────────────────

static void** get_vptr(void* obj) {
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn) — obj is always a live object
    return *reinterpret_cast<void***>(obj);
}
static void set_vptr(void* obj, void** vt) {
    void*** vptr_field = reinterpret_cast<void***>(obj);
    *vptr_field = vt; // the object itself is ordinary writable memory
}

// Itanium ABI vtable shape: [offset-to-top][RTTI] | slot 0, slot 1, ...
// The vptr stored in an object points at slot 0, i.e. past the 2-word prefix.
static constexpr int ABI_PREFIX = 2;
// Dog's virtual slots: speak(), ~Dog() complete-object dtor, ~Dog() deleting dtor.
// (hp::InstanceVtablePatch sizes this from the vtable symbol instead.)
static constexpr int DOG_VTABLE_SLOTS = 3;

// Heap-allocate a copy of prefix + slots.  Returns the address of slot 0 of the
// copy (the value to store in an object's vptr field).
static void** clone_vtable(void** src) {
    const size_t words = ABI_PREFIX + DOG_VTABLE_SLOTS;
    void** alloc = static_cast<void**>(std::calloc(words, sizeof(void*)));
    if (!alloc) {
        perror("calloc");
        std::abort();
    }
    // char* arithmetic avoids GCC -Warray-bounds on the negative offset.
    std::memcpy(alloc, reinterpret_cast<const char*>(src) - ABI_PREFIX * sizeof(void*),
                words * sizeof(void*));
    return alloc + ABI_PREFIX;
}

static void free_vtable_clone(void** clone) {
    std::free(clone - ABI_PREFIX);
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    printf("=== vtable-instance-patch demo ===\n");
    printf(
        "Goal: redirect ONE Dog (fido) by giving it a private vtable copy, leaving rex alone.\n\n");

    Dog fido, rex;
    // Call through base pointers to prevent compiler devirtualization.
    Animal* pa = &fido;
    Animal* pb = &rex;

    printf("Before patch — two dogs speak:\n");
    pa->speak(); // original
    pb->speak(); // original
    printf("\n");

    // Clone fido's vtable (including the ABI prefix) and redirect his vptr.
    void** shared_vtable = get_vptr(&fido);
    void** fido_vtable = clone_vtable(shared_vtable);

    // Patch slot 0 (speak) in fido's private copy only.
    g_original = reinterpret_cast<speak_fn>(shared_vtable[0]);
    fido_vtable[0] = reinterpret_cast<void*>(hook_speak);

    // Point fido's object at his private vtable.
    set_vptr(&fido, fido_vtable);

    printf("After patch — fido uses private vtable, rex uses shared vtable:\n");
    printf("  fido:\n");
    pa->speak(); // → hook
    printf("  rex:\n");
    pb->speak(); // → original (unaffected)
    // RTTI is read through vptr[-1], which the clone copied.
    bool rtti_ok = typeid(*pa) == typeid(Dog);
    printf("  typeid(fido) is still Dog: %s\n\n", rtti_ok ? "yes" : "NO");

    // Revert: restore fido's vptr to the shared vtable, then free the copy.
    set_vptr(&fido, shared_vtable);
    free_vtable_clone(fido_vtable);

    printf("After revert:\n");
    pa->speak();
    pb->speak();
    printf("\n");

    bool pass = g_hook_calls == 1 && rtti_ok;
    printf("Hook fired %d time(s) — expected 1 (only fido, once): %s\n\n", g_hook_calls,
           pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    printf("PASS: vtable-instance-patch\n");
    return 0;
}
