// vtable-live.cpp — minimal, live-codable version of the vtable-shared-patch
// trick, for typing on stage. macOS only (this talk's own machine).
//
// What this leaves out vs. the real techniques/vtable-shared-patch/demo.cpp:
//   - the Linux branch entirely (single platform, so no #ifdef)
//   - the RWX-then-RW fallback chain (one vm_protect call, no retry logic)
//   - the hook/counting harness and the "late" third-instance proof — narrate
//     those live instead of typing them ("and if I make a THIRD cat right now...")
//   - the revert step is left in: reverting is the whole point of calling this
//     technique reversible, and it's one extra line, so it stays.
//
// Build & run:
//   clang++ -std=c++17 -O1 vtable-live.cpp -o vtable-live && ./vtable-live

#include <cstdio>
#include <mach/mach.h>

// Two classes, one shared vtable per class — this is the whole setup.
struct Animal { virtual void speak() { printf("...\n"); } };
struct Dog : Animal { void speak() override { printf("Woof!\n"); } };
struct Cat : Animal { void speak() override { printf("Meow!\n"); } };

// Calling speak() through an opaque Animal* forces a real virtual dispatch —
// a direct tom.speak() on a concrete Cat is something the compiler can (and at
// -O1 does) resolve at compile time, skipping the vtable read entirely, which
// would make the patch below silently do nothing.
static void __attribute__((noinline)) speak(Animal* a) { a->speak(); }

int main() {
    Cat tom, felix;
    Dog fido;
    Animal *pa = &tom, *pb = &felix, *pd = &fido;

    printf("Before:\n");
    speak(pa);
    speak(pb);
    speak(pd);

    // Every object's first 8 bytes are a hidden pointer to its class's vtable
    // (the "vptr") — read it like any other field, through a void**.
    void** cat_vtable = *reinterpret_cast<void***>(&tom);
    void*  original   = cat_vtable[0];           // slot 0 == Cat::speak, saved for revert
    void*  dog_speak  = (*reinterpret_cast<void***>(&fido))[0]; // Dog::speak, read off a live Dog

    // The vtable itself lives in read-only memory (__DATA_CONST on macOS) —
    // one Mach call asks the kernel for a writable window onto that page.
    vm_address_t page = (vm_address_t)cat_vtable & ~((vm_address_t)vm_page_size - 1);
    vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ | VM_PROT_WRITE);

    cat_vtable[0] = dog_speak;   // the one write: every Cat now dispatches through Dog::speak

    vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ); // lock it back down

    printf("\nAfter (one write, every cat):\n");
    speak(pa);   // barks
    speak(pb);   // barks too — never touched directly, same shared table
    speak(pd);   // untouched — a completely separate Dog vtable

    // Revert: write the saved original pointer back.
    vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ | VM_PROT_WRITE);
    cat_vtable[0] = original;
    vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ);

    printf("\nAfter revert:\n");
    speak(pa);
    speak(pb);
    return 0;
}
