/*
 * vtable-shared-patch — patch a vtable slot in-place so ALL instances of a
 * class see the new behaviour without touching any object.
 *
 * Technique: every C++ object whose class has virtual functions starts with a
 * hidden vptr pointing at the class's shared vtable.  Writing one slot in that
 * table redirects every live instance through the new function pointer.
 *
 *   Dog vtable (one copy, shared by fido and rex)
 *   ┌──────────────────────────────┐
 *   │  slot 0: &Dog::speak ──────────► original
 *   └──────────────────────────────┘
 *         ↑ vptr in fido          ↑ vptr in rex   (never touched)
 *
 * After write:
 *   ┌──────────────────────────────┐
 *   │  slot 0: &hook_speak ─────────► hook → original
 *   └──────────────────────────────┘
 *
 * Platform differences:
 *   Linux  — vtables live in .data.rel.ro (r--p file mapping).  mprotect()
 *             with PROT_WRITE triggers a copy-on-write page promotion so the
 *             write goes to a private anonymous page at the same virtual
 *             address.  Object vptrs are never touched.
 *
 * Because the table is shared, objects created AFTER the patch are hooked too
 * (the demo constructs a third Dog to show it).
 *
 *   macOS  — vtables land in __DATA_CONST __const.  mprotect(PROT_WRITE)
 *             is rejected by the Page Protection Layer (PPL / EACCES), but
 *             the Mach vm_protect() call bypasses PPL for __DATA_CONST and
 *             succeeds.  This is exactly what hp::VtablePatch does.  Object
 *             vptrs are never touched.
 */

#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <cstdint>

#ifdef __APPLE__
#include <mach/mach.h>
#else
#include <sys/mman.h>
#endif

// ── Target class ─────────────────────────────────────────────────────────────

struct Animal {
    virtual void speak() { printf("  (original) Animal speaks\n"); }
    virtual ~Animal() = default;
};

struct Dog : Animal {
    void speak() override { printf("  (original) Woof!\n"); }
};

// Virtual call through an opaque Animal* — noinline so the compiler cannot
// devirtualize it into a direct call to Dog::speak (which would skip the vtable).
static void __attribute__((noinline)) speak(Animal* a) {
    a->speak();
}

// ── Hook ─────────────────────────────────────────────────────────────────────

static int g_call_count = 0;
using speak_fn = void (*)(Animal*);
static speak_fn g_original = nullptr;

static void hook_speak(Animal* self) {
    ++g_call_count;
    printf("  [HOOK] intercepted speak() call #%d\n", g_call_count);
    g_original(self);
}

// ── Page protection helpers ───────────────────────────────────────────────────

// Make the page holding `addr` writable.  RWX is tried first (that is what
// hp::make_writable does for code and data alike); RW is the fallback.
static bool unprotect(void* addr) {
#ifdef __APPLE__
    mach_port_t task = mach_task_self();
    vm_address_t page = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    kern_return_t kr =
        vm_protect(task, page, vm_page_size, false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;
    kr = vm_protect(task, page, vm_page_size, false, VM_PROT_READ | VM_PROT_WRITE);
    if (kr == KERN_SUCCESS) return true;
    fprintf(stderr, "vm_protect failed: kr=%d\n", kr);
    return false;
#else
    long pgsz = sysconf(_SC_PAGESIZE);
    void* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(addr) &
                                         ~static_cast<uintptr_t>(pgsz - 1));
    if (mprotect(page, pgsz, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) return true;
    if (mprotect(page, pgsz, PROT_READ | PROT_WRITE) == 0) return true;
    perror("mprotect");
    return false;
#endif
}

// Drop the extra permissions again after a write.
//   macOS: back to read-only, the original protection of __DATA_CONST.
//   Linux: back to RW only (removes the PROT_EXEC we may have added).  The page
//          was r-- under RELRO but rw- without it, where it can share a page
//          with .data — RW is the safe superset of both.  The page remains a
//          private anonymous COW copy either way.
static bool reprotect(void* addr) {
#ifdef __APPLE__
    mach_port_t task = mach_task_self();
    vm_address_t page = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    return vm_protect(task, page, vm_page_size, false, VM_PROT_READ) == KERN_SUCCESS;
#else
    long pgsz = sysconf(_SC_PAGESIZE);
    void* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(addr) &
                                         ~static_cast<uintptr_t>(pgsz - 1));
    return mprotect(page, pgsz, PROT_READ | PROT_WRITE) == 0;
#endif
}

// Write one vtable slot: unprotect → store → reprotect.
static bool write_slot(void** slot, void* value) {
    if (!unprotect(slot)) return false;
    *slot = value;
    if (!reprotect(slot)) fprintf(stderr, "warning: could not restore page protection\n");
    return true;
}

// ── Vtable helper ─────────────────────────────────────────────────────────────

static void** get_vptr(void* obj) {
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn)
    return *reinterpret_cast<void***>(obj);
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    printf("=== vtable-shared-patch demo ===\n");
    printf("Goal: redirect ALL instances of Dog by patching one slot in the shared vtable.\n\n");

    Dog fido, rex;
    Animal* pa = &fido;
    Animal* pb = &rex;

    printf("Before patch — two dogs speak:\n");
    speak(pa);
    speak(pb);
    printf("\n");

    void** vtable = get_vptr(&fido); // shared by both fido and rex
    g_original = reinterpret_cast<speak_fn>(vtable[0]);

    if (!write_slot(&vtable[0], reinterpret_cast<void*>(hook_speak))) {
        fprintf(stderr, "FAIL: could not make vtable page writable\n");
        return 1;
    }

    printf("After patch — same two dogs speak (both via hook, vptrs untouched):\n");
    speak(pa);
    speak(pb);
    // A Dog constructed after the patch gets the same (patched) vtable.
    Dog late;
    Animal* pc = &late;
    printf("  a Dog created after the patch:\n");
    speak(pc);
    printf("\n");

    if (!write_slot(&vtable[0], reinterpret_cast<void*>(g_original))) {
        fprintf(stderr, "FAIL: could not make vtable page writable for revert\n");
        return 1;
    }

    printf("After revert — dogs speak normally again:\n");
    speak(pa);
    speak(pb);
    speak(pc);
    printf("\n");

    bool pass = g_call_count == 3 && vtable[0] == reinterpret_cast<void*>(g_original);
    printf("Hook fired %d time(s) — expected 3: %s\n\n", g_call_count, pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    printf("PASS: vtable-shared-patch\n");
    return 0;
}
