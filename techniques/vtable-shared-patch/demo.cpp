/*
 * vtable-shared-patch — demonstrate patching a shared vtable slot so ALL
 * instances of a class see the new behaviour, without touching any object.
 *
 * Technique: every C++ object whose class has virtual functions starts with
 * a hidden vptr that points at the class's vtable (a table of function
 * pointers).  Overwriting a slot in that shared table affects every live
 * instance instantly.
 *
 *   Animal vtable (shared)
 *   ┌──────────────────────────────┐
 *   │  slot 0: &Animal::speak ───────► original speak()
 *   └──────────────────────────────┘
 *         ↑ vptr in every Animal
 *
 * After patch:
 *   ┌──────────────────────────────┐
 *   │  slot 0: &hook_speak ──────────► hook (counts + calls original)
 *   └──────────────────────────────┘
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>

// ── Target class ─────────────────────────────────────────────────────────────

struct Animal {
    virtual void speak() { printf("  (original) Animal speaks\n"); }
    virtual ~Animal() = default;
};

struct Dog : Animal {
    void speak() override { printf("  (original) Woof!\n"); }
};

// ── Hook state ────────────────────────────────────────────────────────────────

static int g_call_count = 0;
using speak_fn = void (*)(Animal*);
static speak_fn g_original = nullptr;

static void hook_speak(Animal* self) {
    ++g_call_count;
    printf("  [HOOK] intercepted speak() call #%d\n", g_call_count);
    g_original(self); // call original
}

// ── Vtable patching helpers ───────────────────────────────────────────────────

// Extract the vtable pointer from an object (the hidden first field).
static void** get_vptr(void* obj) {
    return *reinterpret_cast<void***>(obj);
}

// Make a memory page writable, overwrite one slot, then restore protection.
static void patch_vtable_slot(void** vtable, int slot, void* new_fn, void** out_original) {
    void** target = vtable + slot;
    *out_original = *target;

    // Align down to page boundary.
    uintptr_t page = reinterpret_cast<uintptr_t>(target) & ~(uintptr_t)(4095);
    mprotect(reinterpret_cast<void*>(page), 4096 * 2, PROT_READ | PROT_WRITE);
    *target = new_fn;
    mprotect(reinterpret_cast<void*>(page), 4096 * 2, PROT_READ);
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    printf("=== vtable-shared-patch demo ===\n\n");

    Dog fido, rex;
    // Call through base pointers to prevent compiler devirtualization.
    // The JVM always dispatches through vtable pointers; this mirrors that.
    Animal* pa = &fido;
    Animal* pb = &rex;

    printf("Before patch — two dogs speak:\n");
    pa->speak();
    pb->speak();
    printf("\n");

    // Both objects share the same Dog vtable. Patch slot 0 (speak).
    void** vtable = get_vptr(&fido);
    patch_vtable_slot(vtable, 0, reinterpret_cast<void*>(hook_speak),
                      reinterpret_cast<void**>(&g_original));

    printf("After patch — same two dogs speak (both via hook):\n");
    pa->speak();
    pb->speak();
    printf("\n");

    // Revert.
    void* dummy;
    patch_vtable_slot(vtable, 0, reinterpret_cast<void*>(g_original), &dummy);

    printf("After revert — dogs speak normally again:\n");
    pa->speak();
    pb->speak();
    printf("\n");

    bool pass = (g_call_count == 2);
    printf("Hook fired %d time(s) — expected 2: %s\n\n", g_call_count, pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    printf("PASS: vtable-shared-patch\n");
    return 0;
}
