/*
 * hotpatch.h — header-only library for hot-patching HotSpot JVM internals
 *              on macOS/aarch64 (SapMachine / OpenJDK 25+).
 *
 * Building blocks
 * ───────────────
 *  1. hp::find_symbol(lib, sym)       — locate private Mach-O symbols at runtime
 *  2. hp::make_writable(ptr, len)     — make __DATA_CONST vtable pages writable
 *     hp::restore_protection(…)       — restore page protection after patching
 *     hp::write_ptr_atomic(loc, val)  — atomic pointer store + dmb ish barrier
 *  3. hp::VtablePatch                 — in-place patch of a shared vtable
 *                                       (affects every instance; requires vm_protect)
 *  4. hp::InstanceVtablePatch         — per-object vtable copy-on-write
 *                                       (affects one object; no mprotect needed)
 *
 * All functions return bool / nullptr on failure and print to stderr.
 *
 * Platform notes
 * ──────────────
 *  • hp::make_writable uses Mach vm_protect, not POSIX mprotect.  On Apple Silicon
 *    the PPL blocks mprotect for __DATA_CONST but allows vm_protect(RW).
 *  • __TEXT pages (JIT code) cannot be made writable on Apple Silicon even with
 *    vm_protect.  See HOT.md §II.
 *  • Vtable slot numbers are version-specific.  Use hp::verify_slot() before
 *    patching to catch mismatches early.
 *
 * Usage — every translation unit that includes this header gets its own copy of
 * each inline function (static linkage).  Safe to include from multiple .cpp files.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#pragma once

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>

namespace hp {

// ─────────────────────────────────────────────────────────────────────────────
// 1.  Symbol scanning
// ─────────────────────────────────────────────────────────────────────────────

/*
 * find_symbol(lib_substr, sym_name)
 *
 * Walk all loaded Mach-O images whose path contains lib_substr and find the
 * first symbol whose name matches sym_name.  Works for private/non-exported
 * symbols (type 'd', 's', 't') that dlsym() cannot find.
 *
 * sym_name may begin with '_' or not; both forms are tried automatically.
 * Returns the symbol's runtime address, or nullptr on failure.
 *
 * Example:
 *   void* heap_field = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
 */
inline void* find_symbol(const char* lib_substr, const char* sym_name) {
    const char* want = sym_name + (sym_name[0] == '_' ? 1 : 0);

    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char* name = _dyld_get_image_name(i);
        if (!name || !strstr(name, lib_substr)) continue;

        intptr_t slide            = _dyld_get_image_vmaddr_slide(i);
        const mach_header_64* mh  = (const mach_header_64*)_dyld_get_image_header(i);
        if (!mh || mh->magic != MH_MAGIC_64) continue;

        const load_command*        lc      = (const load_command*)((char*)mh + sizeof(mach_header_64));
        const symtab_command*      symtab  = nullptr;
        const segment_command_64*  linkedit = nullptr;

        for (uint32_t j = 0; j < mh->ncmds; j++) {
            if (lc->cmd == LC_SYMTAB)
                symtab = (const symtab_command*)lc;
            else if (lc->cmd == LC_SEGMENT_64) {
                const segment_command_64* seg = (const segment_command_64*)lc;
                if (strcmp(seg->segname, "__LINKEDIT") == 0) linkedit = seg;
            }
            lc = (const load_command*)((char*)lc + lc->cmdsize);
        }
        if (!symtab || !linkedit) continue;

        // __LINKEDIT: link_base = vmaddr+slide − fileoff maps file offsets → vm addrs
        const char*      link_base = (const char*)(linkedit->vmaddr + slide - linkedit->fileoff);
        const nlist_64*  syms      = (const nlist_64*)(link_base + symtab->symoff);
        const char*      strtab    = link_base + symtab->stroff;

        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const nlist_64& s = syms[k];
            // Skip debug/stab entries and undefined symbols
            if ((s.n_type & 0xe0) != 0 || s.n_sect == 0) continue;
            const char* sname = strtab + s.n_un.n_strx;
            if (sname[0] == '_') sname++;
            if (strcmp(sname, want) == 0)
                return (void*)(s.n_value + slide);
        }
    }
    fprintf(stderr, "hp::find_symbol: '%s' not found in images containing '%s'\n",
            sym_name, lib_substr);
    return nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
// 2.  Page protection
// ─────────────────────────────────────────────────────────────────────────────

/*
 * make_writable(addr, len)
 *
 * Make the page(s) covering [addr, addr+len) writable via Mach vm_protect.
 * Tries READ|WRITE|EXECUTE first; falls back to READ|WRITE.
 * Returns true on success.  Does NOT restore protection — call restore_protection
 * afterwards if the page should go back to read-only.
 */
inline bool make_writable(void* addr, size_t len) {
    mach_port_t   task     = mach_task_self();
    vm_address_t  page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t     page_len = len + ((vm_address_t)addr - page);

    kern_return_t kr = vm_protect(task, page, page_len, /*set_max=*/false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;

    kr = vm_protect(task, page, page_len, false, VM_PROT_READ | VM_PROT_WRITE);
    if (kr == KERN_SUCCESS) return true;

    fprintf(stderr, "hp::make_writable: vm_protect failed at %p len=%zu (kr=%d)\n",
            addr, len, (int)kr);
    return false;
}

/*
 * restore_protection(addr, len, prot)
 *
 * Restore page protection after patching.  Typical call after patching a
 * vtable slot that lives in __DATA_CONST:
 *   hp::restore_protection(slot_ptr, sizeof(void*), VM_PROT_READ | VM_PROT_EXECUTE);
 */
inline bool restore_protection(void* addr, size_t len, vm_prot_t prot) {
    mach_port_t   task     = mach_task_self();
    vm_address_t  page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t     page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr       = vm_protect(task, page, page_len, false, prot);
    if (kr != KERN_SUCCESS)
        fprintf(stderr, "hp::restore_protection: vm_protect failed at %p (kr=%d)\n",
                addr, (int)kr);
    return kr == KERN_SUCCESS;
}

// ─────────────────────────────────────────────────────────────────────────────
// Internal helpers
// ─────────────────────────────────────────────────────────────────────────────

namespace detail {

// Atomic pointer store with full sequential consistency.
// Prevents the CPU from reordering the vptr write with surrounding loads.
inline void atomic_store_ptr(void*** loc, void** value) {
    __atomic_store_n(loc, value, __ATOMIC_SEQ_CST);
}

// vptr_base_of(vtable_sym_addr) — the in-object vptr points 2 words past the symbol.
// Layout (Itanium ABI):  [offset-to-top][RTTI ptr][vfunc0][vfunc1]...
//                         ^sym                     ^vptr
inline void** vptr_base_of(void* vtable_sym_addr) {
    return (void**)((char*)vtable_sym_addr + 2 * sizeof(void*));
}

} // namespace detail

// ─────────────────────────────────────────────────────────────────────────────
// 2b.  Atomic pointer write with memory barrier
// ─────────────────────────────────────────────────────────────────────────────

/*
 * write_ptr_atomic(location, new_value)
 *
 * Atomically write a pointer value to *location with sequential consistency,
 * followed by a data memory barrier (dmb ish) so that all CPUs see the new
 * value before any subsequent loads/stores.
 *
 * Use this when patching pointer fields that are read by other threads without
 * a lock (e.g. Method::_from_interpreted_entry, Method::_i2i_entry).
 *
 * Example — redirect Method::_from_interpreted_entry to a stub:
 *   void** entry_ptr = (void**)((char*)method + interp_entry_offset);
 *   hp::write_ptr_atomic(entry_ptr, stub_addr);
 */
inline void write_ptr_atomic(void** location, void* new_value) {
    __atomic_store_n(location, new_value, __ATOMIC_SEQ_CST);
    __asm__ volatile("dmb ish" ::: "memory");
}

// ─────────────────────────────────────────────────────────────────────────────
// 3a.  In-place vtable patch  (shared vtable, affects ALL instances)
// ─────────────────────────────────────────────────────────────────────────────

/*
 * verify_slot(lib, vtable_sym, slot, expected_fn)
 *
 * Before patching, confirm that vtable slot N currently holds expected_fn.
 * Returns true if the slot matches, false (+ stderr message) otherwise.
 * Use this to catch vtable layout changes between JVM versions early.
 *
 * Example:
 *   // Slot 10 of JavaThread vtable should be is_hidden_from_external_view()
 *   hp::verify_slot("libjvm", "__ZTV10JavaThread", 10,
 *                   hp::find_symbol("libjvm",
 *                       "__ZNK6Thread28is_hidden_from_external_viewEv"));
 */
inline bool verify_slot(const char* lib, const char* vtable_sym,
                        int slot, void* expected_fn) {
    void* sym = find_symbol(lib, vtable_sym);
    if (!sym) return false;
    void** vptr_base = detail::vptr_base_of(sym);
    void*  actual    = vptr_base[slot];
    if (actual == expected_fn) return true;
    fprintf(stderr,
            "hp::verify_slot: slot %d of %s mismatch — expected %p, got %p\n"
            "  (vtable layout may have changed in this JVM build)\n",
            slot, vtable_sym, expected_fn, actual);
    return false;
}

/*
 * VtablePatch — patch one or more slots of a C++ vtable in-place.
 *
 * The vtable lives in __DATA_CONST and is shared by all instances of the class.
 * Patching it affects every object of that type simultaneously.
 * Requires make_writable (vm_protect) because __DATA_CONST is read-only by default.
 *
 * Itanium ABI vtable layout reminder:
 *   vtable_sym + 0  : offset-to-top (ptrdiff_t)
 *   vtable_sym + 8  : RTTI pointer
 *   vtable_sym + 16 : vfunc slot 0  ← in-object vptr points here
 *   vtable_sym + 24 : vfunc slot 1
 *   …
 *
 * Usage — single slot:
 *   hp::VtablePatch p;
 *   p.apply("libjvm", "__ZTV25VM_G1CollectForAllocation", 0, (void*)my_doit);
 *   // …
 *   p.revert();
 *
 * Usage — multiple slots (one VtablePatch per slot):
 *   hp::VtablePatch p0, p1;
 *   p0.apply("libjvm", "__ZTV10JavaThread", 10, (void*)my_hidden);
 *   p1.apply("libjvm", "__ZTV10JavaThread", 22, (void*)my_name);
 */
struct VtablePatch {
    void** slot_addr = nullptr;   // runtime address of the patched vtable slot
    void*  orig_fn   = nullptr;   // original function pointer (for revert)

    /*
     * apply(lib, vtable_sym, slot, replacement)
     * Optionally call verify_slot() first to guard against layout changes.
     * Returns true on success.
     */
    bool apply(const char* lib, const char* vtable_sym, int slot, void* replacement) {
        void* sym = find_symbol(lib, vtable_sym);
        if (!sym) return false;

        void** base = detail::vptr_base_of(sym);
        slot_addr   = &base[slot];
        orig_fn     = *slot_addr;

        if (!make_writable(slot_addr, sizeof(void*))) return false;
        *slot_addr = replacement;
        __asm__ volatile("dmb ish" ::: "memory");
        return true;
    }

    /* revert() — restore the original function pointer. */
    void revert() {
        if (!slot_addr || !orig_fn) return;
        if (make_writable(slot_addr, sizeof(void*))) {
            *slot_addr = orig_fn;
            __asm__ volatile("dmb ish" ::: "memory");
        }
        slot_addr = nullptr;
        orig_fn   = nullptr;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 3b.  Per-instance vtable swap  (copy-on-write, affects ONE object)
// ─────────────────────────────────────────────────────────────────────────────

/*
 * InstanceVtablePatch — redirect vtable slots for exactly one C++ object.
 *
 * How it works:
 *   1. malloc() a fresh copy of the object's current vtable (nslots entries).
 *   2. Patch the desired slot(s) in the copy.
 *   3. Atomically swap the object's vptr to point at the copy.
 *   All other instances of the class continue using the original shared vtable.
 *
 * Requirements:
 *   • The object must be on the C++ heap (not in a static/global).
 *   • No vm_protect needed — the copy lives in normal heap memory.
 *   • nslots must cover all virtual methods.  Too small → UB on any out-of-range
 *     virtual call.  Too large → wastes a few bytes.  Use a generous upper bound
 *     (e.g. 35 for JavaThread, 32 for defaultStream, 70 for G1CollectedHeap).
 *   • Call revert() before the object is destroyed, or pass the vtable copy to
 *     the object's destructor path so it doesn't free the wrong memory.
 *
 * Usage — single slot (convenience):
 *   hp::InstanceVtablePatch p;
 *   p.apply(java_thread_ptr, 10, (void*)always_hidden, 35);  // nslots
 *   // …
 *   p.revert();
 *
 * Usage — multiple slots (staged):
 *   hp::InstanceVtablePatch p;
 *   if (p.prepare(stream_obj, 32)) {  // nslots
 *       p.patch_slot(1, (void*)my_write);
 *       p.patch_slot(3, (void*)my_flush);
 *       p.commit(stream_obj);
 *   }
 *   // …
 *   p.revert();
 */
struct InstanceVtablePatch {
    void** fake_vtable = nullptr;   // malloc'd copy with patches applied
    void** orig_vtable = nullptr;   // original vptr value (for revert)
    void*** vptr_loc   = nullptr;   // &(object->vptr)  (for revert)
    int    nslots_     = 0;

    /*
     * apply(obj, slot, replacement, nslots) — single-slot convenience.
     * Returns true on success.
     */
    bool apply(void* obj, int slot, void* replacement, int nslots = 64) {
        if (!prepare(obj, nslots)) return false;
        if (!patch_slot(slot, replacement)) { free(fake_vtable); fake_vtable = nullptr; return false; }
        commit(obj);
        return true;
    }

    /*
     * prepare(obj, nslots) — allocate and copy the vtable; do NOT swap the vptr yet.
     * Call patch_slot() for each slot to modify, then commit().
     */
    bool prepare(void* obj, int nslots = 64) {
        orig_vtable = *(void***)obj;
        vptr_loc    = (void***)obj;
        nslots_     = nslots;
        fake_vtable = (void**)malloc((size_t)nslots * sizeof(void*));
        if (!fake_vtable) {
            fprintf(stderr, "hp::InstanceVtablePatch::prepare: malloc(%d slots) failed\n",
                    nslots);
            return false;
        }
        memcpy(fake_vtable, orig_vtable, (size_t)nslots * sizeof(void*));
        return true;
    }

    /*
     * patch_slot(slot, fn) — overwrite slot N in the copy.
     * Returns false if the copy isn't ready or slot is out of range.
     */
    bool patch_slot(int slot, void* fn) {
        if (!fake_vtable) {
            fprintf(stderr, "hp::InstanceVtablePatch::patch_slot: call prepare() first\n");
            return false;
        }
        if (slot < 0 || slot >= nslots_) {
            fprintf(stderr, "hp::InstanceVtablePatch::patch_slot: slot %d out of range [0,%d)\n",
                    slot, nslots_);
            return false;
        }
        fake_vtable[slot] = fn;
        return true;
    }

    /*
     * commit(obj) — atomically swap the object's vptr to the patched copy.
     * Must be called after prepare() + patch_slot().
     */
    void commit(void* obj) {
        if (!fake_vtable) return;
        vptr_loc = (void***)obj;
        detail::atomic_store_ptr((void***)obj, fake_vtable);
    }

    /*
     * revert() — atomically restore the original vptr and free the copy.
     * Safe to call even if apply()/commit() was never called.
     */
    void revert() {
        if (vptr_loc && orig_vtable)
            detail::atomic_store_ptr(vptr_loc, orig_vtable);
        free(fake_vtable);
        fake_vtable = nullptr;
        orig_vtable = nullptr;
        vptr_loc    = nullptr;
        nslots_     = 0;
    }

    /* is_active() — true if the vptr swap is currently installed. */
    bool is_active() const { return vptr_loc != nullptr && fake_vtable != nullptr; }
};

} // namespace hp
