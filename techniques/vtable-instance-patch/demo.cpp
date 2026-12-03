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
 *
 * The Itanium C++ ABI places two words BEFORE the first virtual function
 * pointer: vptr[-2] is the offset-to-top and vptr[-1] is the RTTI pointer.
 * Both must be copied to the private table so that dynamic_cast and type_info
 * queries continue to work correctly on the patched object.
 *
 * Page-protection note: the shared vtable lives in __DATA_CONST on macOS
 * (made read-only by dyld after fixups).  We only READ it here (memcpy), so
 * no mprotect is needed for the source.  The private copy is backed by a
 * plain PROT_READ|PROT_WRITE mmap page — no executable permission required
 * because the copy contains function POINTERS, not code.
 */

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
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn) — obj is always a live object
    return *reinterpret_cast<void***>(obj);
}
static void set_vptr(void* obj, void** vt) {
    void*** vptr_field = reinterpret_cast<void***>(obj);
    // The object (stack or heap) is already writable — no mprotect needed.
    // A direct write to the vptr field is safe.
    *vptr_field = vt;
}

// Copy a vtable, including the two-word Itanium ABI prefix at vptr[-2..−1].
// (offset-to-top and RTTI pointer)  Returns a pointer to slot 0 of the copy
// (i.e. the value that should be stored in the vptr field).
static constexpr int ABI_PREFIX = 2; // words before slot 0
static constexpr int VTABLE_SLOTS = 8;

static void** clone_vtable(void** src) {
    // Allocate an aligned page for the vtable copy.  PROT_READ|PROT_WRITE is
    // sufficient — the copy holds function pointers, not code.
    int total = ABI_PREFIX + VTABLE_SLOTS;
    void** alloc = reinterpret_cast<void**>(
        mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (alloc == MAP_FAILED) {
        perror("mmap");
        std::abort();
    }
    // Copy prefix (src - ABI_PREFIX) + slots (src[0..VTABLE_SLOTS-1]).
    // Use char* arithmetic to avoid GCC -Warray-bounds on the negative offset.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    std::memcpy(alloc, reinterpret_cast<const char*>(src) - ABI_PREFIX * (int)sizeof(void*),
                (size_t)total * sizeof(void*));
    // Return pointer to slot 0 (past the prefix), matching the vptr convention
    return alloc + ABI_PREFIX;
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
    printf("\n");

    // Revert: restore fido's vptr to the shared vtable.
    set_vptr(&fido, shared_vtable);
    // The page containing the vtable copy (alloc, not fido_vtable).
    void** alloc = fido_vtable - ABI_PREFIX;
    munmap(alloc, 4096);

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
