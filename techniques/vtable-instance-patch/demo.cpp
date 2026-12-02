/*
 * vtable-instance-patch — demonstrate patching ONE object's vtable so only
 * that instance sees the new behaviour while other instances are unaffected.
 *
 * Technique: allocate a private copy of the class vtable for a single object
 * and redirect its vptr to that copy.  Patch the copy's slot.  Other objects
 * still use the original shared vtable.
 *
 *   Shared Dog vtable          fido's private vtable copy
 *   ┌─────────────────┐        ┌─────────────────────────┐
 *   │  slot 0: speak ──────────► (unchanged) speak        │
 *   └─────────────────┘      ↗ │  slot 0: hook_speak ◄── │ ← patched
 *         ↑ vptr in rex      │  └─────────────────────────┘
 *                            └── fido's vptr (redirected)
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>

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
    return *reinterpret_cast<void***>(obj);
}
static void set_vptr(void* obj, void** vt) {
    void*** vptr_field = reinterpret_cast<void***>(obj);
    uintptr_t page = reinterpret_cast<uintptr_t>(vptr_field) & ~(uintptr_t)(4095);
    mprotect(reinterpret_cast<void*>(page), 4096, PROT_READ | PROT_WRITE);
    *vptr_field = vt;
    mprotect(reinterpret_cast<void*>(page), 4096, PROT_READ);
}

// Count the vtable length by walking until a null or non-code-looking entry.
// For simplicity just copy a fixed number of slots.
static constexpr int VTABLE_SLOTS = 8;

static void** clone_vtable(void** src) {
    // Allocate an aligned vtable copy on a writable+executable page so we can
    // point fido's vptr at it.
    void** copy = reinterpret_cast<void**>(
        mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (copy == MAP_FAILED) {
        perror("mmap");
        std::abort();
    }
    std::memcpy(copy, src, VTABLE_SLOTS * sizeof(void*));
    return copy;
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    printf("=== vtable-instance-patch demo ===\n\n");

    Dog fido, rex;
    // Call through base pointers to prevent compiler devirtualization.
    Animal* pa = &fido;
    Animal* pb = &rex;

    printf("Before patch — two dogs speak:\n");
    pa->speak(); // original
    pb->speak(); // original
    printf("\n");

    // Clone fido's vtable and redirect his vptr to the copy.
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
    printf("\n");

    // Revert: restore fido's vptr to the shared vtable.
    set_vptr(&fido, shared_vtable);
    munmap(fido_vtable, 4096);

    printf("After revert:\n");
    pa->speak();
    pb->speak();
    printf("\n");

    bool pass = (g_hook_calls == 1);
    printf("Hook fired %d time(s) — expected 1 (only fido, once): %s\n\n", g_hook_calls,
           pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    printf("PASS: vtable-instance-patch\n");
    return 0;
}
