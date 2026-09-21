/*
 * hotpatch.h — header-only library for hot-patching HotSpot JVM internals
 *              on macOS/aarch64 (SapMachine / OpenJDK 25+).
 *
 * Building blocks
 * ───────────────
 *  1. hp::find_symbol(lib, sym)          — locate private Mach-O symbols at runtime
 *  2. hp::make_writable / restore_protection / write_ptr_atomic
 *                                         — page-protection and atomic pointer writes
 *  3. hp::VtableSlot                      — descriptor (class, slot#, method sym, description)
 *     hp::find_vtable_slot(desc)          — resolve slot# at runtime, auto-recover if moved
 *     hp::parse_log_level(options)        — parse "quiet"/"verbose" from agent options
 *  4. hp::VtablePatch                     — in-place patch of a shared vtable
 *                                           (affects every instance; requires vm_protect)
 *  5. hp::InstanceVtablePatch             — per-object vtable copy-on-write
 *                                           (affects one object; no vm_protect needed)
 *
 * Logging
 * ───────
 *  Set hp::g_log_level before calling any hp:: function:
 *    0 = errors only   1 = info (default)   2 = debug/trace
 *  Convenience: call hp::parse_log_level(options) in Agent_OnLoad.
 *  Macros HP_ERR / HP_INFO / HP_DBG are available after including this header.
 *
 * Platform notes
 * ──────────────
 *  • On macOS, make_writable uses Mach vm_protect, not POSIX mprotect.  On Apple
 *    Silicon the PPL blocks mprotect for __DATA_CONST but allows vm_protect(RW).
 *  • On Linux, make_writable / make_text_writable use POSIX mprotect.
 *  • __TEXT pages cannot be made writable on Apple Silicon.  See HOT.md §II.
 *  • Vtable slot numbers are JVM-version-specific.  Use VtableSlot descriptors
 *    with find_vtable_slot() to catch and auto-recover from slot drift.
 *  • InlinePatch supports aarch64 (both macOS and Linux) and x86_64 Linux.
 *    The bounce page uses vm_allocate on macOS, mmap on Linux.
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
#include <pthread.h>
#include <functional>

#ifdef __APPLE__
#  include <mach-o/dyld.h>
#  include <mach-o/loader.h>
#  include <mach-o/nlist.h>
#  include <mach/mach.h>
#  include <libkern/OSCacheControl.h>
#else
#  include <dlfcn.h>
#  include <elf.h>
#  include <link.h>       // dl_iterate_phdr, ElfW
#  include <sys/mman.h>   // mprotect, PROT_*
#  include <unistd.h>
#  include <cerrno>       // errno (mprotect/mmap error paths)
#endif

namespace hp {

// ─────────────────────────────────────────────────────────────────────────────
// Logging
// ─────────────────────────────────────────────────────────────────────────────

// Per-translation-unit log level.  Set via hp::g_log_level = N or parse_log_level().
static int g_log_level = 1;  // 0=errors 1=info 2=debug

/*
 * parse_log_level(options)
 *
 * Extract a log level from an agent options string.
 * Scans for substrings:  "quiet" → 0,  "verbose" → 2,  default → 1.
 * Agents call this once in Agent_OnLoad:
 *   hp::g_log_level = hp::parse_log_level(options);
 */
inline int parse_log_level(const char* options) {
    if (!options) return 1;
    if (strstr(options, "quiet"))   return 0;
    if (strstr(options, "verbose")) return 2;
    return 1;
}

} // namespace hp  (macros must be outside namespace)

// Logging macros — usable anywhere after this header is included.
// Use HP_INFO / HP_ERR / HP_DBG instead of raw fprintf(stderr, ...) in agents.
#define HP_ERR(fmt, ...)  do { if (hp::g_log_level >= 0) \
    fprintf(stderr, "[hotpatch] ERR  " fmt "\n", ##__VA_ARGS__); } while(0)
#define HP_INFO(fmt, ...) do { if (hp::g_log_level >= 1) \
    fprintf(stderr, "[hotpatch] " fmt "\n", ##__VA_ARGS__); } while(0)
#define HP_DBG(fmt, ...)  do { if (hp::g_log_level >= 2) \
    fprintf(stderr, "[hotpatch] DBG  " fmt "\n", ##__VA_ARGS__); } while(0)

namespace hp {

// ─────────────────────────────────────────────────────────────────────────────
// 1.  Symbol scanning
// ─────────────────────────────────────────────────────────────────────────────

// ── find_symbol cache ─────────────────────────────────────────────────────────
//
// Open-addressing hash table keyed on (lib_substr, sym_name).
// Agents call find_symbol once per symbol at startup; without caching, each
// call rescans thousands of Mach-O/ELF symbol table entries (~229 µs each).
// With the cache, repeated calls cost ~10 ns (a few pointer comparisons).
//
// Capacity 512 covers any realistic agent; load factor stays below 25% for
// the current 27-slot descriptor set.  No heap allocation, no STL, no locks —
// safe to use before the JVM starts and from signal handlers.
//
// Sentinel: a cache entry with key_hash==0 is empty.
//           result==HP_SYM_NOT_FOUND means "searched and absent".
//           We never cache a genuine nullptr result — callers already log that.

namespace detail {

static constexpr int    kSymCacheCapacity = 512;  // must be power-of-two
static constexpr uintptr_t kSymNotFoundVal = 1;  // non-null sentinel for "searched, absent"

struct SymCacheEntry {
    uint64_t key_hash;   // 0 = empty slot
    void*    result;     // HP_SYM_NOT_FOUND or real address
};

static SymCacheEntry g_sym_cache[kSymCacheCapacity];

// FNV-1a 64-bit hash over a null-terminated string.
inline uint64_t fnv1a(const char* s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ULL; }
    return h;
}

// Combine two hashes into one non-zero key (0 is the empty sentinel).
inline uint64_t sym_key(const char* lib, const char* sym) {
    uint64_t h = fnv1a(lib) ^ (fnv1a(sym) * 2654435761ULL);
    return h == 0 ? 1 : h;  // 0 is reserved for "empty"
}

// Returns pointer to the cache slot for this key (found or first empty).
inline SymCacheEntry* sym_cache_probe(uint64_t key) {
    uint32_t idx = (uint32_t)(key & (kSymCacheCapacity - 1));
    for (int probe = 0; probe < kSymCacheCapacity; probe++) {
        SymCacheEntry* e = &g_sym_cache[(idx + probe) & (kSymCacheCapacity - 1)];
        if (e->key_hash == 0 || e->key_hash == key) return e;
    }
    return nullptr;  // table full — should never happen at <25% load
}

} // namespace detail

// Clear the symbol cache (useful in tests or after dlopen/dlclose).
inline void clear_symbol_cache() {
    memset(detail::g_sym_cache, 0, sizeof(detail::g_sym_cache));
}

/*
 * find_symbol(lib_substr, sym_name)
 *
 * Walk all loaded Mach-O images whose path contains lib_substr and find the
 * first symbol whose name matches sym_name.  Works for private/non-exported
 * symbols (type 'd', 's', 't') that dlsym() cannot find.
 *
 * Results are cached in a fixed open-addressing table; repeated calls for the
 * same (lib, sym) pair cost ~10 ns instead of ~230 µs.
 *
 * sym_name may begin with '_' or not; both forms are tried automatically.
 * Returns the symbol's runtime address, or nullptr on failure.
 *
 * Example:
 *   void* heap = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
 */
inline void* find_symbol(const char* lib_substr, const char* sym_name) {
    // Cache lookup — O(1) on hit, full scan on miss.
    uint64_t             cache_key = detail::sym_key(lib_substr, sym_name);
    detail::SymCacheEntry* slot    = detail::sym_cache_probe(cache_key);
    if (slot && slot->key_hash == cache_key) {
        return (uintptr_t)slot->result == detail::kSymNotFoundVal ? nullptr : slot->result;
    }

    const char* want = sym_name + (sym_name[0] == '_' ? 1 : 0);
    void* result = nullptr;

#ifdef __APPLE__
    // Scan one Mach-O image's LC_SYMTAB for a symbol matching `want`.
    // Returns the runtime address (n_value + slide), or nullptr if not found.
    // `slide` is the dyld ASLR slide for this image.
    auto scan_macho = [&](const mach_header_64* mh, intptr_t slide) -> void* {
        if (!mh || mh->magic != MH_MAGIC_64) return nullptr;

        const load_command*       lc       = (const load_command*)((char*)mh + sizeof(mach_header_64));
        const symtab_command*     symtab   = nullptr;
        const segment_command_64* linkedit = nullptr;

        for (uint32_t j = 0; j < mh->ncmds; j++) {
            if (lc->cmdsize == 0) break;  // guard against malformed binary
            if (lc->cmd == LC_SYMTAB)
                symtab = (const symtab_command*)lc;
            else if (lc->cmd == LC_SEGMENT_64) {
                const auto* seg = (const segment_command_64*)lc;
                if (strncmp(seg->segname, "__LINKEDIT", 10) == 0) linkedit = seg;
            }
            lc = (const load_command*)((char*)lc + lc->cmdsize);
        }
        if (!symtab || !linkedit || symtab->nsyms == 0) return nullptr;

        // Compute the runtime base of __LINKEDIT data.
        // dyld maps __LINKEDIT at (linkedit->vmaddr + slide); file offsets
        // within __LINKEDIT are relative to the start of the file, so we
        // subtract linkedit->fileoff to convert file offset → runtime address.
        // This is correct because dyld guarantees
        //   (linkedit->vmaddr % pagesize) == (linkedit->fileoff % pagesize).
        const char* link_base = (const char*)((uintptr_t)linkedit->vmaddr + (uintptr_t)slide
                                              - (uintptr_t)linkedit->fileoff);

        // Sanity: symtab and strtab must fall within __LINKEDIT's mapped range.
        uintptr_t le_start = (uintptr_t)linkedit->vmaddr + (uintptr_t)slide;
        uintptr_t le_end   = le_start + linkedit->vmsize;

        const nlist_64* syms_ptr  = (const nlist_64*)(link_base + symtab->symoff);
        const char*     strtab    = link_base + symtab->stroff;

        if ((uintptr_t)syms_ptr < le_start || (uintptr_t)syms_ptr >= le_end) return nullptr;
        if ((uintptr_t)strtab   < le_start || (uintptr_t)strtab   >= le_end) return nullptr;

        // Upper bound on valid string table index.
        uint32_t strtab_size = (uint32_t)(le_end - (uintptr_t)strtab);

        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const nlist_64& s = syms_ptr[k];
            // Skip stab debug entries (N_STAB = 0xe0), undefined symbols, and
            // symbols with no section (absolute / common).
            if ((s.n_type & 0xe0) != 0) continue;  // stab
            if (s.n_sect == NO_SECT)    continue;  // undefined or absolute
            if (s.n_un.n_strx >= strtab_size) continue;  // corrupt string offset
            const char* sname = strtab + s.n_un.n_strx;
            if (sname[0] == '_') sname++;
            if (strcmp(sname, want) == 0)
                return (void*)((uintptr_t)s.n_value + (uintptr_t)slide);
        }
        return nullptr;
    };

    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char* name = _dyld_get_image_name(i);
        if (!name || !strstr(name, lib_substr)) continue;

        intptr_t slide           = _dyld_get_image_vmaddr_slide(i);
        const mach_header_64* mh = (const mach_header_64*)_dyld_get_image_header(i);

        result = scan_macho(mh, slide);
        if (result) { goto found; }

        // Follow LC_REEXPORT_DYLIB chains: symbols may live in a sub-library
        // re-exported under the parent's name (e.g. some libc umbrella setups).
        // libjvm doesn't currently do this, but handle it for correctness.
        if (!mh || mh->magic != MH_MAGIC_64) continue;
        const load_command* lc = (const load_command*)((char*)mh + sizeof(mach_header_64));
        for (uint32_t j = 0; j < mh->ncmds; j++) {
            if (lc->cmdsize == 0) break;
            if (lc->cmd == LC_REEXPORT_DYLIB) {
                const dylib_command* dc = (const dylib_command*)lc;
                const char* sub_path = (const char*)lc + dc->dylib.name.offset;
                // Search the already-loaded image list for this sub-library.
                for (uint32_t si = 0; si < count; si++) {
                    const char* sname = _dyld_get_image_name(si);
                    if (!sname || !strstr(sname, sub_path)) continue;
                    intptr_t sslide = _dyld_get_image_vmaddr_slide(si);
                    const mach_header_64* smh = (const mach_header_64*)_dyld_get_image_header(si);
                    result = scan_macho(smh, sslide);
                    if (result) { goto found; }
                }
            }
            lc = (const load_command*)((char*)lc + lc->cmdsize);
        }
    }
    goto not_found;
    found: ;
#else
    // ELF path: walk loaded shared objects via dl_iterate_phdr,
    // then scan DT_GNU_HASH / DT_SYMTAB for the symbol.
    struct FindCtx {
        const char* lib_substr;
        const char* want;
        void*       result;
    };

    FindCtx ctx{ lib_substr, want, nullptr };

    dl_iterate_phdr([](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
        FindCtx* c = (FindCtx*)data;
        if (!info->dlpi_name || !strstr(info->dlpi_name, c->lib_substr)) return 0;

        // Walk program headers to find PT_DYNAMIC.
        const ElfW(Dyn)* dyn = nullptr;
        for (int i = 0; i < info->dlpi_phnum; i++) {
            if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
                dyn = (const ElfW(Dyn)*)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
                break;
            }
        }
        if (!dyn) return 0;

        const ElfW(Sym)* symtab   = nullptr;
        const char*      strtab   = nullptr;
        const uint32_t*  gnu_hash = nullptr;
        ElfW(Xword)      strsz    = 0;

        for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
            switch (d->d_tag) {
                case DT_SYMTAB:   symtab   = (const ElfW(Sym)*)d->d_un.d_ptr; break;
                case DT_STRTAB:   strtab   = (const char*)d->d_un.d_ptr;      break;
                case DT_STRSZ:    strsz    = d->d_un.d_val;                   break;
                case DT_GNU_HASH: gnu_hash = (const uint32_t*)d->d_un.d_ptr;  break;
                default: break;
            }
        }
        if (!symtab || !strtab || !gnu_hash) return 0;

        // GNU hash table layout:
        //   [0] nbuckets  [1] symoffset  [2] bloom_size  [3] bloom_shift
        //   [4..4+bloom_size*(W/4)-1]  bloom filter words (W=pointer width)
        //   [4+bloom...]  buckets[nbuckets]
        //   [4+bloom+nbuckets...]  chains[]   (one entry per symbol from symoffset)
        //
        // The number of defined symbols = symoffset + chain_length.
        // chain_length is not stored directly; we derive it from the last
        // non-zero bucket's chain terminated by (hash & 1).
        uint32_t nbuckets   = gnu_hash[0];
        uint32_t symoffset  = gnu_hash[1];   // first symbol index with a hash entry
        uint32_t bloom_size = gnu_hash[2];   // number of bloom filter words
        const uint32_t* buckets = gnu_hash + 4 + bloom_size * (sizeof(ElfW(Addr)) / 4);
        const uint32_t* chains  = buckets + nbuckets;

        // Derive the total number of hashed symbols by walking every chain
        // to find the highest index used.  Bound the walk at a generous cap
        // to prevent runaway on a malformed table.
        static constexpr uint32_t kMaxSyms = 1u << 20;  // 1M symbols — safe upper bound
        uint32_t max_idx = symoffset;
        for (uint32_t b = 0; b < nbuckets; b++) {
            uint32_t idx = buckets[b];
            if (idx == 0 || idx < symoffset) continue;
            while (idx < kMaxSyms) {
                uint32_t h = chains[idx - symoffset];
                if (idx > max_idx) max_idx = idx;
                if (h & 1) break;  // end of chain
                idx++;
            }
        }
        uint32_t nsyms = max_idx + 1;  // inclusive upper bound

        for (uint32_t idx = symoffset; idx < nsyms; idx++) {
            const ElfW(Sym)& sym = symtab[idx];
            if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
            if (strsz > 0 && sym.st_name >= (uint32_t)strsz) continue;  // corrupt
            const char* sname = strtab + sym.st_name;
            if (strcmp(sname, c->want) == 0) {
                c->result = (void*)(info->dlpi_addr + sym.st_value);
                return 1;  // stop iteration
            }
        }
        return 0;
    }, &ctx);

    result = ctx.result;
    if (!result) goto not_found;
    found: ;
#endif

    // Cache and return the found address.
    if (slot) { slot->key_hash = cache_key; slot->result = result; }
    return result;

    not_found:
    HP_ERR("find_symbol: '%s' not found in images containing '%s'", sym_name, lib_substr);
    // Cache the miss so repeated lookups for an absent symbol are also fast.
    if (slot) { slot->key_hash = cache_key; slot->result = (void*)detail::kSymNotFoundVal; }
    return nullptr;
}

// (find_symbols_batch removed — find_symbol() caches results after first call)

// ─────────────────────────────────────────────────────────────────────────────
// 2.  Page protection  +  atomic pointer write
// ─────────────────────────────────────────────────────────────────────────────

/*
 * make_writable(addr, len)
 *
 * Make the page(s) covering [addr, addr+len) writable.
 * On macOS uses Mach vm_protect; on Linux uses POSIX mprotect.
 * Tries READ|WRITE|EXECUTE first; falls back to READ|WRITE.
 * Returns true on success.
 *
 * NOTE: Do NOT use this for __TEXT patching (InlinePatch) — the RW-only
 * fallback strips execute from the 16KB page, causing SIGBUS on adjacent
 * functions.  Use make_text_writable() for __TEXT.
 */
inline bool make_writable(void* addr, size_t len) {
#ifdef __APPLE__
    mach_port_t  task     = mach_task_self();
    vm_address_t page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t    page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr = vm_protect(task, page, page_len, false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;
    kr = vm_protect(task, page, page_len, false, VM_PROT_READ | VM_PROT_WRITE);
    if (kr == KERN_SUCCESS) return true;
    HP_ERR("make_writable: vm_protect failed at %p len=%zu (kr=%d)", addr, len, (int)kr);
    return false;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t    plen = len + ((uintptr_t)addr - page);
    if (mprotect((void*)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) return true;
    if (mprotect((void*)page, plen, PROT_READ | PROT_WRITE) == 0) return true;
    HP_ERR("make_writable: mprotect failed at %p len=%zu (errno=%d)", addr, len, errno);
    return false;
#endif
}

/*
 * make_text_writable(addr, len)
 *
 * Like make_writable but only succeeds with RWX — never falls back to RW.
 * Use for patching __TEXT (InlinePatch): a plain RW grant strips execute from
 * the whole 16KB page, which causes SIGBUS on any function sharing that page.
 */
inline bool make_text_writable(void* addr, size_t len) {
#ifdef __APPLE__
    mach_port_t  task     = mach_task_self();
    vm_address_t page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t    page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr = vm_protect(task, page, page_len, false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;
    HP_ERR("make_text_writable: vm_protect(RWX) failed at %p len=%zu (kr=%d)", addr, len, (int)kr);
    return false;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t    plen = len + ((uintptr_t)addr - page);
    if (mprotect((void*)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) return true;
    HP_ERR("make_text_writable: mprotect(RWX) failed at %p len=%zu (errno=%d)", addr, len, errno);
    return false;
#endif
}

/*
 * restore_protection(addr, len, prot)
 *
 * Restore page protection after patching.  Typical use after patching a vtable
 * slot in __DATA_CONST:
 *   macOS: hp::restore_protection(slot_ptr, sizeof(void*), VM_PROT_READ | VM_PROT_EXECUTE);
 *   Linux: hp::restore_protection(slot_ptr, sizeof(void*), PROT_READ | PROT_EXEC);
 */
inline bool restore_protection(void* addr, size_t len,
#ifdef __APPLE__
                               vm_prot_t prot
#else
                               int prot
#endif
) {
#ifdef __APPLE__
    mach_port_t  task     = mach_task_self();
    vm_address_t page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t    page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr      = vm_protect(task, page, page_len, false, prot);
    if (kr != KERN_SUCCESS)
        HP_ERR("restore_protection: vm_protect failed at %p (kr=%d)", addr, (int)kr);
    return kr == KERN_SUCCESS;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t    plen = len + ((uintptr_t)addr - page);
    if (mprotect((void*)page, plen, prot) == 0) return true;
    HP_ERR("restore_protection: mprotect failed at %p (errno=%d)", addr, (int)errno);
    return false;
#endif
}

/*
 * write_ptr_atomic(location, new_value)
 *
 * Atomically write a pointer to *location (sequential consistency) followed by
 * a full data memory barrier so all CPUs see the new value before subsequent
 * loads/stores.  Use for patching Method::_from_interpreted_entry and similar
 * fields that are read by other threads without a lock.
 */
inline void write_ptr_atomic(void** location, void* new_value) {
    __atomic_store_n(location, new_value, __ATOMIC_SEQ_CST);
#ifdef __aarch64__
    __asm__ volatile("dmb ish" ::: "memory");
#endif
}

// ─────────────────────────────────────────────────────────────────────────────
// Internal helpers
// ─────────────────────────────────────────────────────────────────────────────

namespace detail {

inline void atomic_store_ptr(void*** loc, void** value) {
    __atomic_store_n(loc, value, __ATOMIC_SEQ_CST);
}

// Itanium ABI: [offset-to-top][RTTI ptr][vfunc0][vfunc1]...
//                ^vtable_sym              ^vptr
inline void** vptr_base_of(void* vtable_sym_addr) {
    return (void**)((char*)vtable_sym_addr + 2 * sizeof(void*));
}

// ── AgentContext helpers ──────────────────────────────────────────────────────

static constexpr int kMaxPatches  = 16;
static constexpr int kMaxNatives  = 8;
static constexpr int kMaxDeathCbs = 8;

#ifdef _JAVA_JVMTI_H_
struct NativeEntry {
    const char*            class_sig;
    const JNINativeMethod* methods;
    int                    count;
};
#endif // _JAVA_JVMTI_H_

} // namespace detail

// ─────────────────────────────────────────────────────────────────────────────
// 3.  VtableSlot descriptor  +  find_vtable_slot()
// ─────────────────────────────────────────────────────────────────────────────

/*
 * VtableSlot — a self-describing vtable slot.
 *
 * Carrying the expected slot number *and* the method symbol name lets
 * find_vtable_slot() verify the slot at runtime and auto-recover if the JVM
 * build reordered the vtable.
 *
 * Example:
 *   constexpr hp::VtableSlot JAVATHREAD_NAME = {
 *       "libjvm", "__ZTV10JavaThread", 22,
 *       "__ZNK10JavaThread4nameEv", "JavaThread::name()"
 *   };
 */
struct VtableSlot {
    const char* lib;            // library containing the vtable, e.g. "libjvm"
    const char* vtable_sym;     // mangled vtable symbol, e.g. "__ZTV10JavaThread"
    int         expected_slot;  // expected slot index (0-based); -1 = unknown, always scan
    const char* method_sym;     // mangled method symbol used to locate the slot
    const char* description;    // human-readable, e.g. "JavaThread::name()"
};

/*
 * scan_vtable_base(base, method_addr, expected_slot, max_scan, description)
 *
 * Core vtable scan logic, exposed for testing without a JVM.
 *
 * `base`          — pointer to vfunc[0] (result of vptr_base_of, or a synthetic array)
 * `method_addr`   — function pointer to search for
 * `expected_slot` — hint (≥0) or -1 to always scan
 * `max_scan`      — scan slots [0, max_scan)  — i.e. max_scan is exclusive
 * `description`   — human-readable name for log messages
 *
 * Returns the slot index (≥0) or -1 if not found.
 */
inline int scan_vtable_base(void** base, void* method_addr,
                            int expected_slot, int max_scan,
                            const char* description) {
    if (!base || !method_addr || max_scan <= 0) return -1;

    // Fast path: expected_slot >= 0 and it holds the method.
    if (expected_slot >= 0 && expected_slot < max_scan) {
        if (base[expected_slot] == method_addr) {
            HP_DBG("find_vtable_slot: %s confirmed at slot %d", description, expected_slot);
            return expected_slot;
        }
    }

    // Scan [0, max_scan).
    if (expected_slot >= 0)
        HP_DBG("find_vtable_slot: %s not at expected slot %d (got %p, want %p) — scanning...",
               description, expected_slot,
               expected_slot < max_scan ? base[expected_slot] : nullptr, method_addr);
    else
        HP_DBG("find_vtable_slot: %s expected_slot=-1, scanning 0..%d", description, max_scan - 1);

    for (int i = 0; i < max_scan; i++) {
        if (!base[i]) continue;  // null slot — vtable padding or unresolved thunk
        if (base[i] == method_addr) {
            if (expected_slot < 0)
                HP_INFO("find_vtable_slot: %s discovered at slot %d (no hint provided)",
                        description, i);
            else if (i != expected_slot)
                HP_INFO("find_vtable_slot: %s moved from slot %d to %d in this JVM build — auto-recovering",
                        description, expected_slot, i);
            return i;
        }
    }
    HP_ERR("find_vtable_slot: %s not found in vtable slots 0..%d — JVM version incompatible?",
           description, max_scan - 1);
    return -1;
}

/*
 * find_vtable_slot(slot_desc, max_scan)
 *
 * If expected_slot >= 0: check that vtable[expected_slot] == method_sym (fast
 * path, one comparison).  If not, scan slots [0, max_scan) for method_sym.
 * If expected_slot == -1: skip the fast path and scan immediately.
 *   - Found at expected slot: return it immediately.
 *   - Found at different slot N: log a warning, return N (auto-recover).
 *   - Not found anywhere: log an error, return -1.
 *
 * max_scan is exclusive: slots [0, max_scan) are checked.
 * Default covers vtables up to 512 entries (largest in libjvm is ~172 slots).
 *
 * Returns the actual slot index (≥ 0) or -1 on complete failure.
 *
 * Agents use this once at startup via the apply() overloads below.
 */
inline int find_vtable_slot(const VtableSlot& s, int max_scan = 512) {
    void* vtable_sym = find_symbol(s.lib, s.vtable_sym);
    if (!vtable_sym) {
        HP_ERR("find_vtable_slot: vtable symbol '%s' not found — wrong library?", s.vtable_sym);
        return -1;
    }
    void* method_addr = find_symbol(s.lib, s.method_sym);
    if (!method_addr) {
        HP_ERR("find_vtable_slot: method symbol '%s' not found — wrong JVM build?", s.method_sym);
        return -1;
    }

    void** base = detail::vptr_base_of(vtable_sym);
    return scan_vtable_base(base, method_addr, s.expected_slot, max_scan, s.description);
}

// ─────────────────────────────────────────────────────────────────────────────
// 4.  In-place vtable patch  (shared vtable, affects ALL instances)
// ─────────────────────────────────────────────────────────────────────────────

/*
 * verify_slot(lib, vtable_sym, slot, expected_fn)
 *
 * Confirm that vtable slot N currently holds expected_fn.
 * Returns true if the slot matches, false (+ error message) otherwise.
 * Prefer VtableSlot + find_vtable_slot() for new code.
 */
inline bool verify_slot(const char* lib, const char* vtable_sym,
                        int slot, void* expected_fn) {
    void* sym = find_symbol(lib, vtable_sym);
    if (!sym) return false;
    void** vptr_base = detail::vptr_base_of(sym);
    void*  actual    = vptr_base[slot];
    if (actual == expected_fn) return true;
    HP_ERR("verify_slot: slot %d of %s mismatch — expected %p, got %p\n"
           "  (vtable layout may have changed in this JVM build)",
           slot, vtable_sym, expected_fn, actual);
    return false;
}

/*
 * VtablePatch — patch one slot of a C++ vtable in-place.
 *
 * The vtable lives in __DATA_CONST and is shared by all instances of the class.
 * Patching it affects every object of that type simultaneously.
 * Requires make_writable (vm_protect) because __DATA_CONST is read-only.
 *
 * Usage — raw slot number (requires #define HP_ALLOW_RAW_SLOT, UNSAFE):
 *   hp::VtablePatch p;
 *   p.apply("libjvm", "__ZTV25VM_G1CollectForAllocation", 0, (void*)my_doit);
 *   p.revert();
 *
 * Usage — VtableSlot descriptor (preferred, slot auto-discovered):
 *   hp::VtablePatch p;
 *   p.apply(hp::slots::VMOP_G1_COLLECT_FOR_ALLOC_DOIT, (void*)my_doit);
 *   p.revert();
 */
struct VtablePatch {
    void** slot_addr = nullptr;
    void*  orig_fn   = nullptr;

#ifdef HP_ALLOW_RAW_SLOT
    // UNSAFE: raw slot number — prefer the VtableSlot overload below.
    // Gate with #define HP_ALLOW_RAW_SLOT before including this header.
    bool apply(const char* lib, const char* vtable_sym, int slot, void* replacement) {
        void* sym = find_symbol(lib, vtable_sym);
        if (!sym) return false;
        void** base = detail::vptr_base_of(sym);
        slot_addr   = &base[slot];
        orig_fn     = *slot_addr;
        if (!make_writable(slot_addr, sizeof(void*))) return false;
        *slot_addr = replacement;
#ifdef __aarch64__
        __asm__ volatile("dmb ish" ::: "memory");
#endif
        HP_INFO("VtablePatch: applied %s slot %d → %p (was %p)", vtable_sym, slot, replacement, orig_fn);
        return true;
    }
#endif // HP_ALLOW_RAW_SLOT

    // Preferred: resolve slot via VtableSlot descriptor
    bool apply(const VtableSlot& slot, void* replacement) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        void* sym = find_symbol(slot.lib, slot.vtable_sym);
        if (!sym) return false;
        void** base = detail::vptr_base_of(sym);
        slot_addr   = &base[actual];
        orig_fn     = *slot_addr;
        if (!make_writable(slot_addr, sizeof(void*))) return false;
        *slot_addr = replacement;
#ifdef __aarch64__
        __asm__ volatile("dmb ish" ::: "memory");
#endif
        HP_INFO("VtablePatch: applied %s slot %d → %p (was %p)", slot.vtable_sym, actual, replacement, orig_fn);
        return true;
    }

    void revert() {
        if (!slot_addr || !orig_fn) return;
        if (make_writable(slot_addr, sizeof(void*))) {
            *slot_addr = orig_fn;
#ifdef __aarch64__
            __asm__ volatile("dmb ish" ::: "memory");
#endif
            HP_DBG("VtablePatch: reverted");
        }
        slot_addr = nullptr;
        orig_fn   = nullptr;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 5.  Per-instance vtable swap  (copy-on-write, affects ONE object)
// ─────────────────────────────────────────────────────────────────────────────

/*
 * InstanceVtablePatch — redirect vtable slots for exactly one C++ object.
 *
 * How it works:
 *   1. malloc() a fresh copy of the object's current vtable (nslots entries).
 *   2. Patch the desired slot(s) in the copy.
 *   3. Atomically swap the object's vptr to point at the copy.
 *
 * Requirements:
 *   • The object must be on the C++ heap.
 *   • No vm_protect needed — the copy lives in normal heap memory.
 *   • nslots must cover all virtual methods.  Use a generous upper bound
 *     (35 for JavaThread, 32 for defaultStream, 70 for G1CollectedHeap).
 *   • Call revert() before the object is destroyed.
 *
 * Usage — single slot, raw number:
 *   hp::InstanceVtablePatch p;
 *   p.apply(java_thread, 10, (void*)always_hidden, 35);
 *   p.revert();
 *
 * Usage — single slot, VtableSlot descriptor (preferred):
 *   hp::InstanceVtablePatch p;
 *   p.apply(java_thread, hp::slots::JAVATHREAD_IS_HIDDEN, (void*)always_hidden, 35);
 *   p.revert();
 *
 * Usage — multiple slots (staged):
 *   hp::InstanceVtablePatch p;
 *   if (p.prepare(stream_obj, 32)) {
 *       p.patch_slot(1, (void*)my_write);
 *       p.patch_slot(3, (void*)my_flush);
 *       p.commit(stream_obj);
 *   }
 *   p.revert();
 */
struct InstanceVtablePatch {
    void** fake_vtable = nullptr;
    void** orig_vtable = nullptr;
    void*** vptr_loc   = nullptr;
    int    nslots_     = 0;

    // Single-slot convenience, raw slot number
    bool apply(void* obj, int slot, void* replacement, int nslots = 64) {
        if (!prepare(obj, nslots)) return false;
        if (!patch_slot(slot, replacement)) { free(fake_vtable); fake_vtable = nullptr; return false; }
        commit(obj);
        return true;
    }

    // Single-slot convenience, VtableSlot descriptor (preferred)
    bool apply(void* obj, const VtableSlot& slot, void* replacement, int nslots = 64) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return apply(obj, actual, replacement, nslots);
    }

    bool prepare(void* obj, int nslots = 64) {
        orig_vtable = *(void***)obj;
        vptr_loc    = (void***)obj;
        nslots_     = nslots;
        fake_vtable = (void**)malloc((size_t)nslots * sizeof(void*));
        if (!fake_vtable) {
            HP_ERR("InstanceVtablePatch::prepare: malloc(%d slots) failed", nslots);
            return false;
        }
        memcpy(fake_vtable, orig_vtable, (size_t)nslots * sizeof(void*));
        HP_DBG("InstanceVtablePatch::prepare: obj=%p nslots=%d vtable_copy=%p", obj, nslots, fake_vtable);
        return true;
    }

    // Raw slot number
    bool patch_slot(int slot, void* fn) {
        if (!fake_vtable) {
            HP_ERR("InstanceVtablePatch::patch_slot: call prepare() first");
            return false;
        }
        if (slot < 0 || slot >= nslots_) {
            HP_ERR("InstanceVtablePatch::patch_slot: slot %d out of range [0,%d)", slot, nslots_);
            return false;
        }
        HP_DBG("InstanceVtablePatch::patch_slot: slot %d → %p (was %p)", slot, fn, fake_vtable[slot]);
        fake_vtable[slot] = fn;
        return true;
    }

    // VtableSlot descriptor — finds actual slot, then patches
    bool patch_slot(const VtableSlot& slot, void* fn) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return patch_slot(actual, fn);
    }

    void commit(void* obj) {
        if (!fake_vtable) return;
        vptr_loc = (void***)obj;
        detail::atomic_store_ptr((void***)obj, fake_vtable);
        HP_DBG("InstanceVtablePatch::commit: obj=%p vptr → %p", obj, fake_vtable);
    }

    void revert() {
        if (vptr_loc && orig_vtable) {
            detail::atomic_store_ptr(vptr_loc, orig_vtable);
            HP_DBG("InstanceVtablePatch::revert: vptr restored to %p", orig_vtable);
        }
        free(fake_vtable);
        fake_vtable = nullptr;
        orig_vtable = nullptr;
        vptr_loc    = nullptr;
        nslots_     = 0;
    }

    bool is_active() const { return vptr_loc != nullptr && fake_vtable != nullptr; }

    // Returns the original function pointer at slot `s` from the saved vtable copy.
    // Only valid after prepare() has been called.
    void* saved_slot(int s) const {
        if (!orig_vtable || s < 0 || s >= nslots_) return nullptr;
        return orig_vtable[s];
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 6.  Inline trampoline patch  (free function / non-virtual symbol)
// ─────────────────────────────────────────────────────────────────────────────

/*
 * InlinePatch — overwrite the first 16 bytes of a non-virtual function with a
 * trampoline and optionally build a bounce stub so callers can invoke the original.
 *
 * Trampoline layout — aarch64 (macOS + Linux):
 *   [+0]  ldr x9, #8       ; load 64-bit address from PC+8
 *   [+4]  br  x9           ; branch to replacement
 *   [+8]  .quad <replacement>
 *
 * Trampoline layout — x86_64 Linux (12 bytes active, 4 NOP padding):
 *   [+0]  movabs rax, <replacement>   ; 48 B8 <8 bytes>
 *   [+10] jmp rax                     ; FF E0
 *
 * Bounce stub (only allocated when with_bounce=true, needed to call original):
 *   Allocated in a vm_allocate(RX) page on macOS, mmap(RX) on Linux.
 *   Layout (32 bytes):
 *     [+0 ..+15]  saved original 16 bytes
 *     [+16..+27]  trampoline back to fn+16 (arch-specific, same encoding)
 *
 * Usage — replacement only (no call-through needed):
 *   hp::InlinePatch p;
 *   p.apply("libjvm", "__ZN2os14javaTimeMillisEv", (void*)my_millis);
 *   p.revert();
 *
 * Usage — with bounce stub (replacement needs to call original):
 *   hp::InlinePatch p;
 *   p.apply("libjvm", "__ZN8VMThread18evaluate_operationEP12VM_Operation",
 *            (void*)my_eval, true);
 *   auto orig = (void(*)(void*, void*))p.orig_stub();
 *   p.revert();
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Note: on macOS/aarch64 uses vm_protect(RWX) via make_text_writable to write into
 *       libjvm __TEXT without stripping execute from adjacent functions on the
 *       same 16KB page (which vm_protect(RW) would do, causing SIGBUS on callers
 *       of functions near the patched symbol).
 */
struct InlinePatch {
    void*   fn_       = nullptr;
    void*   bounce_   = nullptr;
    uint8_t saved_[16] = {};

    bool apply(const char* lib, const char* sym, void* replacement,
               bool with_bounce = false) {
        fn_ = find_symbol(lib, sym);
        if (!fn_) {
            HP_ERR("InlinePatch: symbol '%s' not found in '%s'", sym, lib);
            return false;
        }

        if (with_bounce) {
#ifdef __APPLE__
            mach_port_t  task = mach_task_self();
            vm_address_t addr = 0;
            kern_return_t kr  = vm_allocate(task, &addr, 4096, VM_FLAGS_ANYWHERE);
            if (kr != KERN_SUCCESS) {
                HP_ERR("InlinePatch: vm_allocate for bounce stub failed: %d", kr);
                return false;
            }
            bounce_ = (void*)addr;
#else
            void* p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (p == MAP_FAILED) {
                HP_ERR("InlinePatch: mmap for bounce stub failed: %d", errno);
                return false;
            }
            bounce_ = p;
#endif
        }

        // Save + patch the inline trampoline.
        // We need to write into libjvm __TEXT.  On Apple Silicon:
        //   - pthread_jit_write_protect_np only works for MAP_JIT regions (not __TEXT).
        //   - vm_protect(RWX) works when the process has the com.apple.security.cs.allow-jit
        //     entitlement (which the JVM has for its JIT). This is the approach async-profiler
        //     and the JVM's own patcher use.
        //   - We must NOT fall back to vm_protect(RW): stripping execute from a 16KB page
        //     causes SIGBUS for any function on the same page (e.g. elapsed_counter).
        if (!make_text_writable(fn_, 16)) {
#ifdef __APPLE__
            if (bounce_) vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            if (bounce_) munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
            return false;
        }
        memcpy(saved_, fn_, 16);

        uint8_t stub[16];
#if defined(__aarch64__)
        // aarch64: LDR x9, #8 ; BR x9 ; <u64 addr>
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9  = 0xD61F0120u;
        uint64_t target = (uint64_t)replacement;
        memcpy(stub + 0, &ldr_x9, 4);
        memcpy(stub + 4, &br_x9,  4);
        memcpy(stub + 8, &target, 8);
#elif defined(__x86_64__)
        // x86_64: movabs rax, <u64 addr> ; jmp rax  (12 bytes, pad with NOPs)
        stub[0]  = 0x48; stub[1] = 0xB8;            // REX.W MOV rax, imm64
        uint64_t target = (uint64_t)replacement;
        memcpy(stub + 2, &target, 8);
        stub[10] = 0xFF; stub[11] = 0xE0;            // JMP rax
        stub[12] = 0x90; stub[13] = 0x90;            // NOP NOP (pad to 14)
        stub[14] = 0x90; stub[15] = 0x90;            // NOP NOP
#else
#  error "InlinePatch: unsupported architecture"
#endif
        memcpy(fn_, stub, 16);
#ifdef __APPLE__
        sys_icache_invalidate(fn_, 16);
        // Restore execute. If RX fails (kr=2 on some kernel configs) try RWX.
        // Never leave as RW-only — that strips execute from the whole 16KB page.
        if (!restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_EXECUTE))
            restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
        __builtin___clear_cache((char*)fn_, (char*)fn_ + 16);
        restore_protection(fn_, 16, PROT_READ | PROT_EXEC);
#endif

        HP_INFO("InlinePatch: patched %s @ %p → %p", sym, fn_, replacement);

        if (bounce_) {
            _write_bounce();
            HP_DBG("InlinePatch: bounce stub @ %p", bounce_);
        }
        return true;
    }

    void revert() {
        if (!fn_) return;
        if (make_text_writable(fn_, 16)) {
            memcpy(fn_, saved_, 16);
#ifdef __APPLE__
            sys_icache_invalidate(fn_, 16);
            if (!restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_EXECUTE))
                restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
            __builtin___clear_cache((char*)fn_, (char*)fn_ + 16);
            restore_protection(fn_, 16, PROT_READ | PROT_EXEC);
#endif
            HP_DBG("InlinePatch: reverted @ %p", fn_);
        }
        if (bounce_) {
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
        }
        fn_ = nullptr;
    }

    // Returns the bounce stub address (callable as the original function).
    // Only valid after apply(..., true).  nullptr if no bounce was requested.
    void* orig_stub() const { return bounce_; }

    bool is_active() const { return fn_ != nullptr; }

private:
    void _write_bounce() {
#ifdef __APPLE__
        mach_port_t task = mach_task_self();
        vm_protect(task, (vm_address_t)bounce_, 4096, false, VM_PROT_READ | VM_PROT_WRITE);
#else
        mprotect(bounce_, 4096, PROT_READ | PROT_WRITE);
#endif

        uint8_t* p = (uint8_t*)bounce_;
        memcpy(p, saved_, 16);                       // original first 16 bytes

#if defined(__aarch64__)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9  = 0xD61F0120u;
        uint64_t resume = (uint64_t)fn_ + 16;        // continue in libjvm after trampoline
        memcpy(p + 16, &ldr_x9, 4);
        memcpy(p + 20, &br_x9,  4);
        memcpy(p + 24, &resume, 8);
#elif defined(__x86_64__)
        uint64_t resume = (uint64_t)fn_ + 16;
        p[16] = 0x48; p[17] = 0xB8;                  // movabs rax, imm64
        memcpy(p + 18, &resume, 8);
        p[26] = 0xFF; p[27] = 0xE0;                  // jmp rax
#endif

        __builtin___clear_cache((char*)bounce_, (char*)bounce_ + 32);
#ifdef __APPLE__
        vm_protect(task, (vm_address_t)bounce_, 4096, false, VM_PROT_READ | VM_PROT_EXECUTE);
#else
        mprotect(bounce_, 4096, PROT_READ | PROT_EXEC);
#endif
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// 7.  AgentContext — fluent RAII wrapper for JVMTI agent boilerplate
// ─────────────────────────────────────────────────────────────────────────────

/*
 * AgentContext — owns jvmtiEnv, manages VtablePatch list, native registration
 * queue, and on_death callbacks.  Designed to be declared at file scope and
 * initialized in Agent_OnLoad via a fluent chain.
 *
 * Typical usage:
 *
 *   static hp::AgentContext g_ctx;
 *
 *   JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
 *       return g_ctx.init(vm, options, "my-agent")
 *           .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE, replacement)
 *           .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
 *           .on_death([] { fprintf(stderr, "bye\n"); })
 *           .commit();
 *   }
 *
 * The VMDeath and ClassPrepare callbacks are static functions that retrieve the
 * AgentContext* via JVMTI environment-local storage (set by commit()).  No file-
 * scope globals or extern declarations are needed — the pointer travels through
 * the jvmtiEnv itself.  Agents may name their context anything they like.
 *
 * If any step fails, ok() is false and subsequent calls are no-ops.
 * commit() reverts any patches applied so far and returns JNI_ERR on failure.
 *
 * NOTE: AgentContext requires JVMTI headers (jvmti.h / jni.h).  It is only
 * compiled when _JAVA_JVMTI_H_ is defined, i.e. when the including TU has
 * already included <jvmti.h>.  Agent source files naturally satisfy this because
 * they include jvmti.h before hotpatch.h.
 */

#ifdef _JAVA_JVMTI_H_

struct AgentContext {
    jvmtiEnv*  jvmti_   = nullptr;
    bool       ok_      = true;
    const char* name_   = nullptr;

    VtablePatch              patches_[detail::kMaxPatches];
    int                      npatch_  = 0;
    detail::NativeEntry      natives_[detail::kMaxNatives];
    int                      nnative_ = 0;
    std::function<void()>    death_cbs_[detail::kMaxDeathCbs];
    int                      ndeath_  = 0;

    AgentContext& init(JavaVM* vm, const char* options, const char* agent_name) {
        if (!ok_) return *this;
        name_ = agent_name;
        hp::g_log_level = hp::parse_log_level(options);
        if (vm->GetEnv((void**)&jvmti_, JVMTI_VERSION_1_2) != JNI_OK) {
            HP_ERR("%s: failed to get JVMTI env", name_);
            ok_ = false;
        }
        return *this;
    }

    bool ok() const { return ok_; }

    template<typename Fn>
    AgentContext& patch(const VtableSlot& slot, Fn replacement, Fn* out_orig = nullptr) {
        if (!ok_) return *this;
        if (npatch_ >= detail::kMaxPatches) {
            HP_ERR("%s: too many patches (max %d)", name_, detail::kMaxPatches);
            ok_ = false;
            return *this;
        }
        VtablePatch& p = patches_[npatch_];
        if (!p.apply(slot, (void*)replacement)) {
            HP_ERR("%s: patch failed for %s", name_, slot.description);
            ok_ = false;
            return *this;
        }
        if (out_orig) *out_orig = (Fn)p.orig_fn;
        npatch_++;
        return *this;
    }

    AgentContext& natives(const char* class_sig,
                          const JNINativeMethod* methods, int count) {
        if (!ok_) return *this;
        if (nnative_ >= detail::kMaxNatives) {
            HP_ERR("%s: too many native registrations (max %d)", name_, detail::kMaxNatives);
            ok_ = false;
            return *this;
        }
        natives_[nnative_++] = { class_sig, methods, count };
        return *this;
    }

    AgentContext& on_death(std::function<void()> fn) {
        if (!ok_) return *this;
        if (ndeath_ >= detail::kMaxDeathCbs) {
            HP_ERR("%s: too many on_death callbacks (max %d) — ignoring extra", name_, detail::kMaxDeathCbs);
            return *this;  // cosmetic callback overflow: warn and drop, don't abort
        }
        death_cbs_[ndeath_++] = std::move(fn);
        return *this;
    }

    jint commit() {
        if (!ok_) {
            revert_all();
            return JNI_ERR;
        }
        if (!jvmti_) return JNI_ERR;

        // Store this pointer in JVMTI env-local storage so static callbacks can reach it
        // without file-scope globals or extern declarations.
        jvmti_->SetEnvironmentLocalStorage(this);

        jvmtiEventCallbacks cbs{};
        cbs.ClassPrepare = _on_class_prepare;
        cbs.VMDeath      = _on_vm_death;
        jvmti_->SetEventCallbacks(&cbs, sizeof(cbs));

        if (nnative_ > 0) {
            jvmti_->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
        }
        jvmti_->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

        HP_INFO("%s: initialized (%d patches, %d native registrations)",
                name_, npatch_, nnative_);
        return JNI_OK;
    }

    void revert_all() {
        for (int i = npatch_ - 1; i >= 0; i--) patches_[i].revert();
        npatch_ = 0;
        HP_DBG("%s: all patches reverted", name_ ? name_ : "?");
    }

    jvmtiEnv* jvmti() const { return jvmti_; }

private:
    static AgentContext* _from_env(jvmtiEnv* jvmti) {
        void* p = nullptr;
        jvmti->GetEnvironmentLocalStorage(&p);
        return static_cast<AgentContext*>(p);
    }

    static void JNICALL _on_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni,
                                          jthread, jclass klass) {
        AgentContext* ctx = _from_env(jvmti);
        if (!ctx) return;
        char* sig = nullptr;
        if (jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
            return;
        for (int i = 0; i < ctx->nnative_; i++) {
            if (strcmp(sig, ctx->natives_[i].class_sig) == 0) {
                jni->RegisterNatives(klass,
                                     ctx->natives_[i].methods,
                                     ctx->natives_[i].count);
            }
        }
        jvmti->Deallocate((unsigned char*)sig);
    }

    static void JNICALL _on_vm_death(jvmtiEnv* jvmti, JNIEnv*) {
        AgentContext* ctx = _from_env(jvmti);
        if (!ctx) return;
        ctx->revert_all();
        for (int i = 0; i < ctx->ndeath_; i++) ctx->death_cbs_[i]();
    }
};

#endif // _JAVA_JVMTI_H_

} // namespace hp
