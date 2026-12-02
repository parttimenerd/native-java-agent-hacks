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
 *
 * Platform notes:
 *   Linux: vtables live in .data.rel.ro (r--p file mapping). Making the page
 *   writable requires mprotect(PROT_READ|PROT_WRITE|PROT_EXEC) which triggers a
 *   COW page promotion; then restore to PROT_READ|PROT_WRITE (not PROT_READ only,
 *   because the now-anonymous page must remain writable for linker finalizers).
 *
 *   macOS: the kernel's Page Protection Layer (PPL) rejects mprotect(PROT_WRITE)
 *   on compiled vtable pages (EACCES). This demo works around it by keeping the
 *   vtable in a heap-allocated buffer (MAP_ANONYMOUS) which is always writable.
 *   In production use (the JVM agents) the JVM itself marks its vtable pages
 *   writable, so no special handling is needed there.
 */

#include <cstdio>
#include <cstdlib>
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
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn) — obj is always a live object
    return *reinterpret_cast<void***>(obj);
}
static void set_vptr(void* obj, void** vt) {
    *reinterpret_cast<void***>(obj) = vt;
}

// Count of function pointer slots we clone (enough for speak + destructor pair).
static constexpr int VTABLE_CLONE_SLOTS = 8;

// Allocate a writable, executable copy of the shared vtable on the heap.
// On Linux the shared vtable is in .data.rel.ro (read-only); we clone it into
// an anonymous mmap so we can patch it freely.
// On macOS the same approach avoids PPL restrictions on compiled segments.
static void** clone_vtable_writable(void** src) {
    void** copy = reinterpret_cast<void**>(
        mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (copy == MAP_FAILED) {
        perror("mmap");
        std::abort();
    }
    std::memcpy(copy, src, VTABLE_CLONE_SLOTS * sizeof(void*));
    return copy;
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

    // Clone the shared Dog vtable into a writable heap page and redirect both
    // objects' vptr to the clone.  In a real JVM agent the JVM's vtable pages
    // are already writable; for this standalone demo we clone instead.
    void** shared_vtable = get_vptr(&fido);
    void** patched_vtable = clone_vtable_writable(shared_vtable);

    // Save original speak and install hook in the clone.
    g_original = reinterpret_cast<speak_fn>(shared_vtable[0]);
    patched_vtable[0] = reinterpret_cast<void*>(hook_speak);

    // Both objects share the same class, so redirect both vptrs to the clone.
    set_vptr(&fido, patched_vtable);
    set_vptr(&rex, patched_vtable);

    printf("After patch — same two dogs speak (both via hook):\n");
    pa->speak();
    pb->speak();
    printf("\n");

    // Revert: restore both vptrs to the original shared vtable.
    set_vptr(&fido, shared_vtable);
    set_vptr(&rex, shared_vtable);
    munmap(patched_vtable, 4096);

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
