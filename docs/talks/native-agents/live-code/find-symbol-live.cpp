// find-symbol-live.cpp — minimal, live-codable version of the find-symbol
// trick, for typing on stage. macOS only (this talk's own machine).
//
// What this leaves out vs. the real techniques/find-symbol/demo.cpp:
//   - the entire Linux/ELF branch (dl_iterate_phdr, DT_SYMTAB, GNU-hash
//     bucket-and-chain walking) — single platform, so no #ifdef at all
//   - the missing-symbol / missing-library negative-case checks — narrate
//     those live instead of typing them
//   - looks up "sprintf" (same choice as the real demo) rather than a JVM
//     symbol, so this never needs a java process running on stage
//
// Build & run:
//   clang++ -std=c++17 -O1 find-symbol-live.cpp -o find-symbol-live && ./find-symbol-live

#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/nlist.h>

// Walk every Mach-O image dyld has loaded, scan the one matching lib_substr's
// own symbol table (LC_SYMTAB) directly — this is what dlsym() refuses to do
// for a symbol HotSpot never exports, like Universe::_collectedHeap.
static void* find_symbol(const char* lib_substr, const char* want) {
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char* name = _dyld_get_image_name(i);
        if (!name || !strstr(name, lib_substr)) continue;

        intptr_t slide = _dyld_get_image_vmaddr_slide(i);
        auto* mh = (const mach_header_64*)_dyld_get_image_header(i);

        // Find LC_SYMTAB and the __LINKEDIT segment among this image's load commands.
        auto* lc = (const load_command*)((const char*)mh + sizeof(mach_header_64));
        const symtab_command* symtab = nullptr;
        const segment_command_64* linkedit = nullptr;
        for (uint32_t j = 0; j < mh->ncmds; j++) {
            if (lc->cmd == LC_SYMTAB) symtab = (const symtab_command*)lc;
            if (lc->cmd == LC_SEGMENT_64 &&
                strcmp(((const segment_command_64*)lc)->segname, "__LINKEDIT") == 0)
                linkedit = (const segment_command_64*)lc;
            lc = (const load_command*)((const char*)lc + lc->cmdsize);
        }
        if (!symtab || !linkedit) continue;

        // __LINKEDIT's file offsets become runtime addresses via this one formula.
        const char* link_base = (const char*)(linkedit->vmaddr + slide - linkedit->fileoff);
        auto* syms   = (const nlist_64*)(link_base + symtab->symoff);
        const char* strtab = link_base + symtab->stroff;

        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const char* sym_name = strtab + syms[k].n_un.n_strx;
            if (sym_name[0] == '_') sym_name++;   // Mach-O prefixes C symbols with '_'
            if (strcmp(sym_name, want) == 0) return (void*)(syms[k].n_value + slide);
        }
    }
    return nullptr;
}

int main() {
    void* via_dlsym = dlsym(RTLD_DEFAULT, "sprintf");
    void* via_scan  = find_symbol("libsystem_c", "sprintf");

    printf("dlsym:       %p\n", via_dlsym);
    printf("find_symbol: %p  (%s dlsym)\n", via_scan, via_scan == via_dlsym ? "matches" : "DIFFERS FROM");

    // Call it through the address we found ourselves, no linked prototype needed.
    using sprintf_fn = int (*)(char*, const char*, ...);
    char buf[64];
    ((sprintf_fn)via_scan)(buf, "%d + %d = %d", 3, 4, 7);
    printf("called through find_symbol's address: %s\n", buf);
    return 0;
}
