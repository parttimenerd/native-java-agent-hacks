/*
 * find-symbol — locate a symbol in a loaded shared library at runtime without
 * linking against it, then call it through the discovered address.
 *
 * Technique: walk the platform's loaded-image list and scan the symbol table of
 * each matching library until the target name is found.
 *
 *   macOS  — _dyld_image_count() / _dyld_get_image_header() iterate loaded
 *             Mach-O images.  LC_SYMTAB inside each image holds the symbol table
 *             (nlist_64 entries).  The runtime address is n_value + ASLR slide.
 *
 *   Linux  — dl_iterate_phdr() walks the loaded ELF objects.  PT_DYNAMIC holds
 *             DT_SYMTAB (the dynamic symbol table) and DT_GNU_HASH (bucket-and-
 *             chain index).  The runtime address is st_value + load bias.
 *
 * This demo finds the C library's "sprintf" at runtime, checks the address
 * against dlsym(), and calls it through the discovered pointer.  It also
 * checks that lookups of a missing symbol or library return nullptr.
 *
 * The same approach (hp::find_symbol in hotpatch.h) is used by all agents in
 * this repository to locate private JVM symbols like Universe::_collectedHeap
 * and TemplateInterpreter::_active_table that are not exported in any header.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>

#include <dlfcn.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#else
#include <elf.h>
#include <link.h>
#endif

// ── Platform-specific symbol scan ────────────────────────────────────────────

#ifdef __APPLE__

/*
 * Walk all Mach-O images loaded by dyld.  For each one whose dyld name contains
 * lib_substr, scan its LC_SYMTAB for a symbol whose name (after stripping a
 * leading '_') matches sym_name.  Returns the runtime address on the first
 * match, or nullptr.
 *
 * Key address arithmetic:
 *   link_base = linkedit_vmaddr + slide − linkedit_fileoff
 *   runtime_addr = n_value + slide
 */
static void* find_symbol_macho(const char* lib_substr, const char* sym_name) {
    // Strip one leading '_' from sym_name — Mach-O C symbols have a leading '_'
    // in the symbol table but callers supply the C name without it.
    const char* want = (sym_name[0] == '_') ? sym_name + 1 : sym_name;

    uint32_t image_count = _dyld_image_count();
    for (uint32_t i = 0; i < image_count; i++) {
        const char* image_name = _dyld_get_image_name(i);
        if (!image_name || !strstr(image_name, lib_substr)) continue;

        intptr_t slide = _dyld_get_image_vmaddr_slide(i);
        // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn)
        const mach_header_64* mh = (const mach_header_64*)_dyld_get_image_header(i);
        if (!mh || mh->magic != MH_MAGIC_64) continue;

        // Walk load commands to find LC_SYMTAB and the __LINKEDIT segment.
        const load_command* lc = (const load_command*)((const char*)mh + sizeof(mach_header_64));
        const symtab_command* symtab = nullptr;
        const segment_command_64* linkedit = nullptr;

        for (uint32_t j = 0; j < mh->ncmds; j++) {
            if (lc->cmdsize == 0) break;
            if (lc->cmd == LC_SYMTAB)
                symtab = (const symtab_command*)lc;
            else if (lc->cmd == LC_SEGMENT_64) {
                const auto* seg = (const segment_command_64*)lc;
                if (strncmp(seg->segname, "__LINKEDIT", 10) == 0) linkedit = seg;
            }
            lc = (const load_command*)((const char*)lc + lc->cmdsize);
        }

        if (!symtab || !linkedit || symtab->nsyms == 0) continue;

        // __LINKEDIT maps file data at (vmaddr + slide), but file offsets within
        // it are measured from the file start.  Subtracting fileoff converts from
        // file offset to runtime address.
        const char* link_base = (const char*)((uintptr_t)linkedit->vmaddr + (uintptr_t)slide -
                                              (uintptr_t)linkedit->fileoff);

        const nlist_64* syms = (const nlist_64*)(link_base + symtab->symoff);
        const char* strtab = link_base + symtab->stroff;

        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const nlist_64& s = syms[k];
            if ((s.n_type & 0xe0) != 0) continue; // skip stab debug entries
            if (s.n_sect == NO_SECT) continue;    // skip undefined / absolute
            const char* sname = strtab + s.n_un.n_strx;
            if (sname[0] == '_') sname++;
            if (strcmp(sname, want) == 0) return (void*)((uintptr_t)s.n_value + (uintptr_t)slide);
        }
    }
    return nullptr;
}

#else // Linux ELF

struct FindCtx {
    const char* lib_substr;
    const char* sym_name;
    void* result;
};

/*
 * dl_iterate_phdr callback: for each loaded ELF whose path contains lib_substr,
 * walk DT_SYMTAB (indexed via DT_GNU_HASH) looking for sym_name.
 */
static int find_in_phdr(struct dl_phdr_info* info, size_t /*size*/, void* data) {
    FindCtx* ctx = (FindCtx*)data;
    if (!info->dlpi_name || !strstr(info->dlpi_name, ctx->lib_substr)) return 0;

    // Find PT_DYNAMIC.
    const ElfW(Dyn)* dyn = nullptr;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = (const ElfW(Dyn)*)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 0;

    const ElfW(Sym)* symtab = nullptr;
    const char* strtab = nullptr;
    const uint32_t* gnu_hash = nullptr;

    for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_SYMTAB:
            symtab = (const ElfW(Sym)*)d->d_un.d_ptr;
            break;
        case DT_STRTAB:
            strtab = (const char*)d->d_un.d_ptr;
            break;
        case DT_GNU_HASH:
            gnu_hash = (const uint32_t*)d->d_un.d_ptr;
            break;
        default:
            break;
        }
    }
    if (!symtab || !strtab || !gnu_hash) return 0;

    // GNU hash layout: [nbuckets][symoffset][bloom_size][bloom_shift]
    //                   [bloom words...][buckets...][chains...]
    uint32_t nbuckets = gnu_hash[0];
    uint32_t symoffset = gnu_hash[1];
    uint32_t bloom_size = gnu_hash[2];
    const uint32_t* buckets = gnu_hash + 4 + bloom_size * (sizeof(ElfW(Addr)) / 4);
    const uint32_t* chains = buckets + nbuckets;

    // Derive symbol count: walk every chain to find the highest index.
    static constexpr uint32_t kMaxSyms = 1u << 20;
    uint32_t max_idx = symoffset;
    for (uint32_t b = 0; b < nbuckets; b++) {
        uint32_t idx = buckets[b];
        if (idx == 0 || idx < symoffset) continue;
        while (idx < kMaxSyms) {
            if (idx > max_idx) max_idx = idx;
            if (chains[idx - symoffset] & 1) break;
            idx++;
        }
    }

    for (uint32_t idx = symoffset; idx <= max_idx; idx++) {
        const ElfW(Sym) & sym = symtab[idx];
        if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
        const char* sname = strtab + sym.st_name;
        if (strcmp(sname, ctx->sym_name) == 0) {
            ctx->result = (void*)(info->dlpi_addr + sym.st_value);
            return 1; // stop iteration
        }
    }
    return 0;
}

static void* find_symbol_elf(const char* lib_substr, const char* sym_name) {
    FindCtx ctx{lib_substr, sym_name, nullptr};
    dl_iterate_phdr(find_in_phdr, &ctx);
    return ctx.result;
}

#endif // platform

// ── Portable wrapper ──────────────────────────────────────────────────────────

/*
 * find_symbol(lib_substr, sym_name)
 *
 * Scan every loaded image whose path contains lib_substr.  On macOS strip one
 * leading '_' from sym_name to match the Mach-O convention; on Linux use the
 * name as-is.  Returns the runtime virtual address, or nullptr.
 */
static void* find_symbol(const char* lib_substr, const char* sym_name) {
#ifdef __APPLE__
    return find_symbol_macho(lib_substr, sym_name);
#else
    return find_symbol_elf(lib_substr, sym_name);
#endif
}

// ── Main ──────────────────────────────────────────────────────────────────────

using sprintf_fn = int (*)(char*, const char*, ...);

// Format through the discovered pointer and compare with the expected string.
template <typename... Args>
static bool check_call(sprintf_fn fn, const char* expect, const char* fmt, Args... args) {
    char buf[64] = {};
    int n = fn(buf, fmt, args...);
    bool ok = n == (int)strlen(expect) && strcmp(buf, expect) == 0;
    printf("  fn(buf, \"%s\", ...)  →  \"%s\": %s\n", fmt, buf, ok ? "PASS" : "FAIL");
    return ok;
}

int main() {
    printf("=== find-symbol demo ===\n");
    printf("Goal: locate 'sprintf' by scanning the in-memory symbol table — no link-time dep.\n\n");

    // sprintf lives in libsystem_c.dylib on macOS (a sub-library of libSystem)
    // and in libc.so.6 on Linux.  The Mach-O symbol is "_sprintf"; the scanner
    // strips the leading '_' so the same C name works on both platforms.
#ifdef __APPLE__
    const char* lib = "libsystem_c";
#else
    const char* lib = "libc.so";
#endif
    const char* sym = "sprintf";

    printf("Scanning '%s' for symbol '%s'...\n", lib, sym);
    void* addr = find_symbol(lib, sym);
    if (!addr) {
        fprintf(stderr, "FAIL: symbol not found\n");
        return 1;
    }
    printf("  discovered address: %p\n", addr);

    // Compare against the dynamic linker's answer.  They can legitimately
    // differ (e.g. an interposed or IFUNC-resolved symbol), so calling through
    // the pointer below is the authoritative check.
    void* expected = dlsym(RTLD_DEFAULT, sym);
    printf("  dlsym reference:    %p  (%s)\n\n", expected,
           addr == expected ? "match" : "differ — verifying by calling through it");

    printf("Calling through the discovered pointer (no link-time declaration):\n");
    auto fn = reinterpret_cast<sprintf_fn>(addr);
    bool ok = check_call(fn, "3 + 4 = 7", "%d + %d = %d", 3, 4, 7) &&
              check_call(fn, "hello-world", "hello-%s", "world");
    printf("\n");

    // Negative lookups must fail cleanly rather than return a bogus address.
    printf("Negative lookups:\n");
    bool no_sym = find_symbol(lib, "hp_no_such_symbol_xyz") == nullptr;
    bool no_lib = find_symbol("hp-no-such-library", sym) == nullptr;
    printf("  missing symbol  → nullptr: %s\n", no_sym ? "PASS" : "FAIL");
    printf("  missing library → nullptr: %s\n\n", no_lib ? "PASS" : "FAIL");

    if (!ok || !no_sym || !no_lib) {
        fprintf(stderr, "FAIL: find-symbol\n");
        return 1;
    }
    printf("PASS: find-symbol\n");
    return 0;
}
