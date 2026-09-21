/*
 * hotpatch.h — header-only library for hot-patching HotSpot JVM internals.
 *
 * Building blocks
 * ───────────────
 *  1. hp::find_symbol(lib, sym)       — locate private symbols at runtime
 *  2. hp::make_writable / restore_protection
 *                                     — page-protection primitives
 *  3. hp::VtableSlot                  — descriptor for a virtual dispatch slot
 *     hp::find_vtable_slot(desc)      — resolve slot index by scanning the vtable
 *     hp::scan_vtable_base(...)       — low-level scan helper (for testing)
 *  4. hp::AgentContext                — RAII patch factory; owns and reverts all patches
 *     ag.patch_vtable<Fn>(...)        — patch a shared vtable slot (all instances)
 *     ag.patch_inline<Fn>(...)        — overwrite a non-virtual function
 *     ag.patch_instance_vtable(...)   — redirect one object's virtual dispatch
 *  5. hp::log_patch_inventory()       — dump active patches to log
 *  6. hp::parse_log_level(options)    — parse log level from agent options string
 *
 * Quick start
 * ───────────
 *  static hp::AgentContext g_ctx("my-agent");
 *
 *  jint Agent_OnLoad(JavaVM* vm, char* options, void*) {
 *      hp::g_log_level = hp::parse_log_level(options);
 *      jvmtiEnv* jvmti = nullptr;
 *      if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;
 *
 *      static const hp::VtableSlot MY_SLOT = {
 *          "libjvm", "__ZTV...", "_ZN...4doitEv", "ClassName::doit()"
 *      };
 *      using DoitFn = void(*)(void*);
 *      auto& p = g_ctx.patch_vtable<DoitFn>(
 *          MY_SLOT.lib, MY_SLOT.vtable_sym, MY_SLOT.method_sym, my_doit_hook);
 *      if (!g_ctx.ok()) {
 *          fprintf(stderr, "hotpatch failed: %s\n", g_ctx.error_message().data());
 *          return JNI_ERR;
 *      }
 *      g_orig_doit = p.orig;
 *
 *      jvmtiEventCallbacks cbs{};
 *      cbs.VMDeath = [](jvmtiEnv*, JNIEnv*) { g_ctx.revert_all(); };
 *      jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
 *      jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
 *      return JNI_OK;
 *  }
 *
 * Logging
 * ───────
 *  0 = errors only  1 = info (default)  2 = debug  3 = trace
 *  hp::g_log_level = hp::parse_log_level(options);  // in Agent_OnLoad
 *  HOTPATCH_LOG env var: error | warn | info | debug | trace
 *  HP_USE_SPDLOG: define to redirect HP_* macros to a "hotpatch" spdlog logger.
 *
 * Platform notes
 * ──────────────
 *  • macOS uses Mach vm_protect; Linux uses POSIX mprotect.
 *  • Apple Silicon PPL blocks mprotect on __DATA_CONST — use make_writable().
 *  • InlinePatch supports aarch64 (macOS + Linux) and x86_64 Linux.
 *    The bounce page uses vm_allocate on macOS, mmap on Linux.
 *  • Vtable slot numbers change between JDK versions — use VtableSlot descriptors
 *    with find_vtable_slot() to scan at runtime (never hardcode a slot number).
 *
 * Verified on: SapMachine 25/OpenJDK 25 aarch64 macOS Sequoia, x86_64 Linux.
 */

#pragma once

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <pthread.h>
#include <mutex>
#include <functional>
#include <string_view>
#include <type_traits>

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
    if (options) {
        if (strstr(options, "quiet"))   return 0;
        if (strstr(options, "verbose")) return 2;
        if (strstr(options, "trace"))   return 3;
    }
    const char* env = getenv("HOTPATCH_LOG");
    if (env) {
        if (strcmp(env, "error") == 0 || strcmp(env, "warn") == 0) return 0;
        if (strcmp(env, "info")  == 0) return 1;
        if (strcmp(env, "debug") == 0) return 2;
        if (strcmp(env, "trace") == 0) return 3;
    }
    return 1;  // default: info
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
#define HP_TRACE(fmt, ...) do { if (hp::g_log_level >= 3) \
    fprintf(stderr, "[hotpatch] TRACE " fmt "\n", ##__VA_ARGS__); } while(0)

// IMPORTANT: spdlog uses fmt-style format strings ({}), NOT printf-style (%s/%d/%p).
// When HP_USE_SPDLOG is defined, all HP_* call sites must use fmt syntax.
// The fprintf (default) backend uses printf-style — the two are incompatible.
// Current call sites use printf-style and will NOT interpolate arguments under spdlog.
// TODO: migrate call sites to fmt-style when HP_USE_SPDLOG becomes the primary build.
#ifdef HP_USE_SPDLOG
// Override the fprintf macros with spdlog calls when HP_USE_SPDLOG is defined.
// spdlog must be on the include path (provided by the CMake build).
#  undef HP_ERR
#  undef HP_INFO
#  undef HP_DBG
#  undef HP_TRACE
#  include <spdlog/spdlog.h>
#  include <spdlog/sinks/stdout_color_sinks.h>
#  define HP_ERR(fmt, ...)   do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->error(fmt, ##__VA_ARGS__); } while(0)
#  define HP_INFO(fmt, ...)  do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->info(fmt, ##__VA_ARGS__); } while(0)
#  define HP_DBG(fmt, ...)   do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->debug(fmt, ##__VA_ARGS__); } while(0)
#  define HP_TRACE(fmt, ...) do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->trace(fmt, ##__VA_ARGS__); } while(0)
#endif

namespace hp {

// ─────────────────────────────────────────────────────────────────────────────
// Logging initialisation
// ─────────────────────────────────────────────────────────────────────────────

/// Initialise the hotpatch logger. Called automatically by AgentContext.
/// Safe to call multiple times — only initialises once (std::call_once).
inline void init_logging() {
#ifdef HP_USE_SPDLOG
    static std::once_flag once;
    std::call_once(once, []() {
        try {
            if (!spdlog::get("hotpatch")) {
                auto logger = spdlog::stderr_color_mt("hotpatch");
                spdlog::level::level_enum lvl =
                    g_log_level == 0 ? spdlog::level::err  :
                    g_log_level == 1 ? spdlog::level::info :
                    g_log_level == 2 ? spdlog::level::debug :
                                       spdlog::level::trace;
                logger->set_level(lvl);
                spdlog::set_default_logger(logger);
            }
        } catch (...) {
            // Logger with this name already registered by another agent — tolerate.
        }
    });
#endif
}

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

// Returns true if the page containing `addr` is readable.
inline bool is_readable(const void* addr) {
#ifdef __APPLE__
    vm_address_t a = (vm_address_t)addr;
    vm_size_t    sz = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = vm_region_64(mach_task_self(), &a, &sz,
                                    VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &cnt, &obj);
    return kr == KERN_SUCCESS
        && a <= (vm_address_t)addr          // region starts at or before addr
        && (info.protection & VM_PROT_READ);
#else
    // Note: mincore() vec & 1 tests page residency (in RAM), not read permission.
    // A mapped-but-unfaulted page returns false (false negative).
    // For vtable scanning this is acceptable: JVM vtables are always resident.
    unsigned char vec = 0;
    return mincore((void*)((uintptr_t)addr & ~4095UL), 4096, &vec) == 0 && (vec & 1);
#endif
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
    if (!lib_substr || !sym_name) {
        HP_ERR("find_symbol: null argument (lib=%s sym=%s)",
               lib_substr ? lib_substr : "null",
               sym_name   ? sym_name   : "null");
        return nullptr;
    }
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
    if (!addr) { HP_ERR("make_writable: null addr"); return false; }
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
    if (!addr) { HP_ERR("make_text_writable: null addr"); return false; }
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
    if (!addr) { HP_ERR("restore_protection: null addr"); return false; }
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

// For writing a function pointer into a vtable slot
inline void atomic_store_ptr(void** loc, void* value) {
    __atomic_store_n(loc, value, __ATOMIC_SEQ_CST);
}

// Itanium ABI: [offset-to-top][RTTI ptr][vfunc0][vfunc1]...
//                ^vtable_sym              ^vptr
inline void** vptr_base_of(void* vtable_sym_addr) {
    return (void**)((char*)vtable_sym_addr + 2 * sizeof(void*));
}

// ── Patch base class ──────────────────────────────────────────────────────────

struct PatchBase {
    virtual void revert_base() = 0;
    virtual ~PatchBase() = default;
};

// ── Process-global patch registry ────────────────────────────────────────────

enum class PatchType { Vtable, Inline, Instance };

struct PatchRecord {
    PatchType   type;
    bool        active;
    const char* sym;
    void*       slot_ptr;   // key for deactivation (vtable: address of slot; others: fn address)
    void*       orig_addr;
    void*       repl_addr;
};

static constexpr int kMaxRegistry = 64;

struct PatchRegistry {
    PatchRecord        entries[kMaxRegistry] = {};
    int                count = 0;
    std::mutex         lock;
    PatchRegistry() = default;
    ~PatchRegistry() = default;
};

inline PatchRegistry& g_registry() {
    static PatchRegistry r;
    return r;
}

inline void registry_add(PatchType t, const char* sym, void* slot_ptr, void* orig, void* repl) {
    PatchRegistry& r = g_registry();
    std::lock_guard<std::mutex> guard(r.lock);
    for (int i = 0; i < r.count; i++) {
        if (r.entries[i].slot_ptr == slot_ptr) {
            r.entries[i] = { t, true, sym, slot_ptr, orig, repl };
            return;
        }
    }
    for (int i = 0; i < r.count; i++) {
        if (!r.entries[i].active) {
            r.entries[i] = { t, true, sym, slot_ptr, orig, repl };
            return;
        }
    }
    if (r.count < kMaxRegistry) {
        r.entries[r.count++] = { t, true, sym, slot_ptr, orig, repl };
        return;
    }
    HP_ERR("patch registry full (max %d)", kMaxRegistry);
}

// Deactivate by slot_ptr key (used by VtablePatch::revert() where slot_ptr is unique per patch).
// For InlinePatch and InstanceVtablePatch, use fn_saved_ / vptr_loc_saved_ as slot_ptr key.
inline void registry_deactivate_by_slot(void* slot_ptr) {
    PatchRegistry& r = g_registry();
    std::lock_guard<std::mutex> guard(r.lock);
    for (int i = 0; i < r.count; i++) {
        if (r.entries[i].slot_ptr == slot_ptr) {
            r.entries[i].active = false;
            break;
        }
    }
}

inline void registry_reactivate_by_slot(void* slot_ptr) {
    PatchRegistry& r = g_registry();
    std::lock_guard<std::mutex> guard(r.lock);
    for (int i = 0; i < r.count; i++) {
        if (r.entries[i].slot_ptr == slot_ptr) {
            r.entries[i].active = true;
            break;
        }
    }
}

} // namespace detail

// ─────────────────────────────────────────────────────────────────────────────
// 3.  VtableSlot descriptor  +  find_vtable_slot()
// ─────────────────────────────────────────────────────────────────────────────

/// Descriptor for a virtual dispatch slot to be located at runtime by scanning
/// the vtable. No slot number is stored — scanning is fast (~75 ns worst case)
/// and slot numbers change between JDK versions, so hardcoding them is fragile.
struct VtableSlot {
    const char* lib;         ///< Library path substring, e.g. "libjvm"
    const char* vtable_sym;  ///< Mangled vtable symbol, e.g. "__ZTV25VM_G1CollectForAllocation"
    const char* method_sym;  ///< Mangled method symbol, e.g. "_ZN25VM_G1CollectForAllocation4doitEv"
    const char* description; ///< Human-readable name for logs, e.g. "VM_G1CollectForAllocation::doit()"
};

/*
 * scan_vtable_base(base, method_addr, max_scan, description)
 *
 * Core vtable scan logic, exposed for testing without a JVM.
 *
 * `base`        — pointer to vfunc[0] (result of vptr_base_of, or a synthetic array)
 * `method_addr` — function pointer to search for
 * `max_scan`    — scan slots [0, max_scan)  — i.e. max_scan is exclusive
 * `description` — human-readable name for log messages
 *
 * Returns the slot index (≥0) or -1 if not found.
 */
inline int scan_vtable_base(void** base, void* method_addr,
                            int max_scan, const char* description) {
    if (!base || !method_addr || max_scan <= 0) return -1;
    if (!detail::is_readable(base)) {
        HP_ERR("scan_vtable_base: %s — base %p is not readable", description ? description : "?", (void*)base);
        return -1;
    }

    HP_DBG("scan_vtable_base: %s scanning 0..%d", description, max_scan - 1);

    for (int i = 0; i < max_scan; i++) {
        if (!base[i]) continue;  // null slot — vtable padding or unresolved thunk
        if (base[i] == method_addr) {
            return i;
        }
    }
    return -1;
}

/*
 * find_vtable_slot(slot_desc, max_scan)
 *
 * Locate the vtable slot for the given VtableSlot descriptor by scanning the
 * vtable for the method symbol. max_scan is exclusive: slots [0, max_scan)
 * are checked. Default covers vtables up to 512 entries.
 *
 * Returns the actual slot index (≥ 0) or -1 on failure.
 *
 * Agents use this once at startup via the apply() overloads below.
 */
inline int find_vtable_slot(const VtableSlot& s, int max_scan = 512) {
    void* vtable = find_symbol(s.lib, s.vtable_sym);
    if (!vtable) {
        HP_ERR("find_vtable_slot: vtable symbol '%s' not found", s.vtable_sym);
        return -1;
    }
    void* method = find_symbol(s.lib, s.method_sym);
    if (!method) {
        HP_ERR("find_vtable_slot: method symbol '%s' not found", s.method_sym);
        return -1;
    }
    void** base = (void**)vtable + 2;
    int slot = scan_vtable_base(base, method, max_scan, s.description);
    if (slot >= 0)
        HP_INFO("find_vtable_slot: %s found at slot %d", s.description, slot);
    else
        HP_ERR("find_vtable_slot: %s not found in 0..%d", s.description, max_scan - 1);
    return slot;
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
 * VtablePatch<Fn> — typed patch of one slot in a C++ vtable in-place.
 *
 * The vtable lives in __DATA_CONST and is shared by all instances of the class.
 * Patching it affects every object of that type simultaneously.
 * Requires make_writable (vm_protect) because __DATA_CONST is read-only.
 *
 * `orig` is set on success and can be called from the hook to reach the original.
 * `slot_ptr` is nullptr after revert() but apply() can restore from slot_ptr_saved_.
 *
 * Use via AgentContext::patch_vtable<Fn>(...).
 */
template<typename Fn>
struct VtablePatch : detail::PatchBase {
    static_assert(std::is_pointer<Fn>::value, "VtablePatch: Fn must be a function pointer type");

    Fn     orig            = nullptr;  // Original fn — non-null on success, callable from hook
    void** slot_ptr        = nullptr;  // nullptr after revert()
    void** slot_ptr_saved_ = nullptr;  // never cleared — used by apply()
    Fn     repl_           = nullptr;

    bool is_active() const { return slot_ptr != nullptr; }

    void revert_base() override { revert(); }

    void revert() {
        if (!slot_ptr || !orig) return;
        void** sp = slot_ptr;   // save before clearing
        if (make_writable(slot_ptr, sizeof(void*))) {
            detail::atomic_store_ptr(slot_ptr, (void*)orig);
#ifdef __APPLE__
            restore_protection(slot_ptr, sizeof(void*), VM_PROT_READ | VM_PROT_EXECUTE);
#else
            restore_protection(slot_ptr, sizeof(void*), PROT_READ | PROT_EXEC);
#endif
        }
        slot_ptr = nullptr;
        detail::registry_deactivate_by_slot(sp);
        HP_INFO("VtablePatch: reverted");
    }

    bool apply() {
        if (is_active()) { HP_ERR("VtablePatch::apply: already active — call revert() first"); return false; }
        if (!slot_ptr_saved_ || !repl_) return false;
        slot_ptr = slot_ptr_saved_;
        if (!make_writable(slot_ptr, sizeof(void*))) { slot_ptr = nullptr; return false; }
        detail::atomic_store_ptr(slot_ptr, (void*)repl_);
#ifdef __APPLE__
        restore_protection(slot_ptr, sizeof(void*), VM_PROT_READ | VM_PROT_EXECUTE);
#else
        restore_protection(slot_ptr, sizeof(void*), PROT_READ | PROT_EXEC);
#endif
        detail::registry_reactivate_by_slot(slot_ptr);
        return true;
    }

    bool _init(const char* lib, const char* vtable_sym, const char* method_sym, Fn replacement) {
        VtableSlot s{ lib, vtable_sym, method_sym, method_sym };
        int slot = find_vtable_slot(s);
        if (slot < 0) return false;
        void* vtable = find_symbol(lib, vtable_sym);
        if (!vtable) return false;
        void** base = (void**)vtable + 2;
        slot_ptr        = base + slot;
        slot_ptr_saved_ = slot_ptr;
        orig   = (Fn)*slot_ptr;
        repl_  = replacement;
        if (!make_writable(slot_ptr, sizeof(void*))) {
            slot_ptr = nullptr; slot_ptr_saved_ = nullptr; orig = nullptr;
            return false;
        }
        detail::atomic_store_ptr(slot_ptr, (void*)replacement);
#ifdef __APPLE__
        restore_protection(slot_ptr, sizeof(void*), VM_PROT_READ | VM_PROT_EXECUTE);
#else
        restore_protection(slot_ptr, sizeof(void*), PROT_READ | PROT_EXEC);
#endif
        HP_INFO("VtablePatch: applied %s slot %d → %p (was %p)", vtable_sym, slot, (void*)replacement, (void*)orig);
        detail::registry_add(detail::PatchType::Vtable, vtable_sym, slot_ptr, (void*)orig, (void*)replacement);
        return true;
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
 *   p.apply(java_thread, my_slot_descriptor, (void*)always_hidden, 35);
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
struct InstanceVtablePatch : detail::PatchBase {
    void**  fake_vtable   = nullptr;
    void**  orig_vtable   = nullptr;
    void*** vptr_loc      = nullptr;
    void*** vptr_loc_saved_ = nullptr;  // never cleared — used by apply()
    int     nslots_       = 0;
    void*   orig          = nullptr;  // original fn at the patched slot (single-slot convenience)
    bool    dirty_        = false;
    bool    installed_    = false;

    ~InstanceVtablePatch() {
        free(fake_vtable);
        fake_vtable = nullptr;
    }

    void revert_base() override { revert(); }

    // Re-apply after revert() — uses saved vptr_loc and existing fake_vtable
    bool apply() {
        if (is_active()) { HP_ERR("InstanceVtablePatch::apply: already active"); return false; }
        if (!fake_vtable || !vptr_loc_saved_ || !dirty_) return false;
        vptr_loc = vptr_loc_saved_;
        detail::atomic_store_ptr((void***)vptr_loc, fake_vtable);
        detail::registry_reactivate_by_slot(vptr_loc_saved_);
        installed_ = true;
        return true;
    }

    // Single-slot convenience, raw slot number
    bool apply(void* obj, int slot, void* replacement, int nslots = 64) {
        if (!prepare(obj, nslots)) return false;
        if (!patch_slot(slot, replacement)) { free(fake_vtable); fake_vtable = nullptr; return false; }
        orig = orig_vtable ? orig_vtable[slot] : nullptr;
        commit(obj);
        detail::registry_add(detail::PatchType::Instance, "InstanceVtablePatch",
                             vptr_loc_saved_, orig, replacement);
        return true;
    }

    // Single-slot convenience, VtableSlot descriptor (preferred)
    bool apply(void* obj, const VtableSlot& slot, void* replacement, int nslots = 64) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return apply(obj, actual, replacement, nslots);
    }

    bool prepare(void* obj, int nslots = 64) {
        if (fake_vtable) {
            HP_ERR("InstanceVtablePatch::prepare: patch already prepared");
            return false;
        }
        orig_vtable = *(void***)obj;
        vptr_loc    = (void***)obj;
        nslots_     = nslots;
        dirty_      = false;
        installed_  = false;
        fake_vtable = (void**)malloc((size_t)nslots * sizeof(void*));
        if (!fake_vtable) {
            HP_ERR("InstanceVtablePatch::prepare: malloc(%d slots) failed", nslots);
            return false;
        }
        memcpy(fake_vtable, orig_vtable, (size_t)nslots * sizeof(void*));
        HP_DBG("InstanceVtablePatch::prepare: obj=%p nslots=%d vtable_copy=%p", obj, nslots, (void*)fake_vtable);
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
        dirty_ = false;
        for (int i = 0; i < nslots_; ++i) {
            if (fake_vtable[i] != orig_vtable[i]) {
                dirty_ = true;
                break;
            }
        }
        return true;
    }

    // VtableSlot descriptor — finds actual slot, then patches
    bool patch_slot(const VtableSlot& slot, void* fn) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return patch_slot(actual, fn);
    }

    void commit(void* obj) {
        if (!fake_vtable || !dirty_) return;
        vptr_loc        = (void***)obj;
        vptr_loc_saved_ = vptr_loc;
        detail::atomic_store_ptr((void***)obj, fake_vtable);
        installed_ = true;
        HP_DBG("InstanceVtablePatch::commit: obj=%p vptr → %p", obj, (void*)fake_vtable);
    }

    void revert() {
        if (vptr_loc && orig_vtable) {
            detail::atomic_store_ptr(vptr_loc, orig_vtable);
            HP_DBG("InstanceVtablePatch::revert: vptr restored to %p", (void*)orig_vtable);
        }
        detail::registry_deactivate_by_slot(vptr_loc_saved_);
        vptr_loc    = nullptr;
        installed_  = false;
        // vptr_loc_saved_ intentionally NOT cleared — needed for apply()
        // orig_vtable intentionally NOT cleared — needed for saved_slot() and re-apply metadata
        // fake_vtable intentionally NOT freed here — freed in destructor, needed for re-apply
        // nslots_ intentionally NOT cleared — paired with preserved orig_vtable/fake_vtable state
    }

    bool is_active() const { return installed_; }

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
/*
 * InlinePatch<Fn> — typed trampoline patch for a non-virtual function.
 *
 * Overwrites the first 16 bytes of the target function with a trampoline
 * and allocates a bounce stub so callers can invoke the original.
 *
 * `orig` is always set to the bounce stub on success; call orig(...) to reach
 * the original function from inside the replacement.
 *
 * Trampoline layout — aarch64:
 *   [+0]  ldr x9, #8       ; load 64-bit address from PC+8
 *   [+4]  br  x9           ; branch to replacement
 *   [+8]  .quad <replacement>
 *
 * Trampoline layout — x86_64 (12 bytes active, 4 NOP padding):
 *   [+0]  movabs rax, <replacement>   ; 48 B8 <8 bytes>
 *   [+10] jmp rax                     ; FF E0
 *
 * Bounce stub (always allocated):
 *   Allocated in vm_allocate(RX) page on macOS, mmap(RX) on Linux.
 *   Layout (32 bytes):
 *     [+0 ..+15]  saved original 16 bytes
 *     [+16..+27]  trampoline back to fn+16
 *
 * Use via AgentContext::patch_inline<Fn>(...).
 */
template<typename Fn>
struct InlinePatch : detail::PatchBase {
    static_assert(std::is_pointer<Fn>::value, "InlinePatch: Fn must be a function pointer type");

    Fn      orig        = nullptr;  // bounce stub typed as Fn — call to reach original
    void*   fn_         = nullptr;  // patched function address (nullptr after revert)
    void*   fn_saved_   = nullptr;  // permanent copy for re-apply
    void*   repl_saved_ = nullptr;  // replacement stored for re-apply
    void*   bounce_     = nullptr;  // bounce stub page
    uint8_t saved_[16]  = {};       // original first 16 bytes

    bool is_active() const { return fn_ != nullptr; }
    void revert_base() override { revert(); }

    bool _init(const char* lib, const char* sym, Fn replacement) {
        fn_ = find_symbol(lib, sym);
        if (!fn_) {
            HP_ERR("InlinePatch: symbol '%s' not found in '%s'", sym, lib);
            return false;
        }
        fn_saved_   = fn_;
        repl_saved_ = (void*)replacement;

        // Always allocate bounce stub
#ifdef __APPLE__
        mach_port_t  task = mach_task_self();
        vm_address_t addr = 0;
        kern_return_t kr  = vm_allocate(task, &addr, 4096, VM_FLAGS_ANYWHERE);
        if (kr != KERN_SUCCESS) {
            HP_ERR("InlinePatch: vm_allocate for bounce stub failed: %d", kr);
            fn_ = nullptr;
            return false;
        }
        bounce_ = (void*)addr;
#else
        void* p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            HP_ERR("InlinePatch: mmap for bounce stub failed: %d", errno);
            fn_ = nullptr;
            return false;
        }
        bounce_ = p;
#endif

        if (!make_text_writable(fn_, 16)) {
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
            fn_     = nullptr;
            return false;
        }
        memcpy(saved_, fn_, 16);
        _write_trampoline((void*)replacement);

#ifdef __APPLE__
        sys_icache_invalidate(fn_, 16);
        if (!restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_EXECUTE))
            restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
        __builtin___clear_cache((char*)fn_, (char*)fn_ + 16);
        restore_protection(fn_, 16, PROT_READ | PROT_EXEC);
#endif

        HP_INFO("InlinePatch: patched %s @ %p → %p", sym, fn_, (void*)replacement);
        detail::registry_add(detail::PatchType::Inline, sym, fn_saved_, fn_saved_, (void*)replacement);

        _write_bounce();
        orig = (Fn)bounce_;
        HP_DBG("InlinePatch: bounce stub @ %p", bounce_);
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
        orig = nullptr;
        fn_  = nullptr;
        detail::registry_deactivate_by_slot(fn_saved_);
        // fn_saved_ and repl_saved_ intentionally kept for re-apply
    }

    bool apply() {
        if (is_active()) { HP_ERR("InlinePatch::apply: already active — call revert() first"); return false; }
        if (!fn_saved_ || !repl_saved_) return false;
        fn_ = fn_saved_;

        // Re-allocate bounce stub
#ifdef __APPLE__
        mach_port_t  task = mach_task_self();
        vm_address_t addr = 0;
        kern_return_t kr  = vm_allocate(task, &addr, 4096, VM_FLAGS_ANYWHERE);
        if (kr != KERN_SUCCESS) { fn_ = nullptr; return false; }
        bounce_ = (void*)addr;
#else
        void* p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { fn_ = nullptr; return false; }
        bounce_ = p;
#endif

        if (!make_text_writable(fn_, 16)) {
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr; fn_ = nullptr;
            return false;
        }
        _write_trampoline(repl_saved_);
#ifdef __APPLE__
        sys_icache_invalidate(fn_, 16);
        if (!restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_EXECUTE))
            restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
        __builtin___clear_cache((char*)fn_, (char*)fn_ + 16);
        restore_protection(fn_, 16, PROT_READ | PROT_EXEC);
#endif
        _write_bounce();
        orig = (Fn)bounce_;
        detail::registry_reactivate_by_slot(fn_saved_);
        return true;
    }

private:
    void _write_trampoline(void* replacement) {
        uint8_t stub[16];
#if defined(__aarch64__)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9  = 0xD61F0120u;
        uint64_t target = (uint64_t)replacement;
        memcpy(stub + 0, &ldr_x9, 4);
        memcpy(stub + 4, &br_x9,  4);
        memcpy(stub + 8, &target, 8);
#elif defined(__x86_64__)
        stub[0]  = 0x48; stub[1] = 0xB8;
        uint64_t target = (uint64_t)replacement;
        memcpy(stub + 2, &target, 8);
        stub[10] = 0xFF; stub[11] = 0xE0;
        stub[12] = 0x90; stub[13] = 0x90;
        stub[14] = 0x90; stub[15] = 0x90;
#else
#  error "InlinePatch: unsupported architecture"
#endif
        memcpy(fn_, stub, 16);
    }

    void _write_bounce() {
#ifdef __APPLE__
        mach_port_t task = mach_task_self();
        vm_protect(task, (vm_address_t)bounce_, 4096, false, VM_PROT_READ | VM_PROT_WRITE);
#else
        mprotect(bounce_, 4096, PROT_READ | PROT_WRITE);
#endif

        uint8_t* p = (uint8_t*)bounce_;
        memcpy(p, saved_, 16);  // original first 16 bytes

#if defined(__aarch64__)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9  = 0xD61F0120u;
        uint64_t resume = (uint64_t)fn_ + 16;
        memcpy(p + 16, &ldr_x9, 4);
        memcpy(p + 20, &br_x9,  4);
        memcpy(p + 24, &resume, 8);
#elif defined(__x86_64__)
        uint64_t resume = (uint64_t)fn_ + 16;
        p[16] = 0x48; p[17] = 0xB8;
        memcpy(p + 18, &resume, 8);
        p[26] = 0xFF; p[27] = 0xE0;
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
// 7.  AgentContext — RAII patch manager (constructor-only, no JVMTI dependency)
// ─────────────────────────────────────────────────────────────────────────────

/*
 * AgentContext — owns typed VtablePatch<Fn>, InlinePatch<Fn>, and
 * InstanceVtablePatch objects.  Patches are applied immediately via
 * patch_vtable<Fn>(), patch_inline<Fn>(), or patch_instance_vtable().
 * All patches are reverted and deleted in the destructor (RAII).
 *
 * ok() returns false after the first failed patch.  error_message() names
 * the failing symbol.  Subsequent patch calls still execute (best effort).
 *
 * Typical usage:
 *
 *   static hp::AgentContext g_ctx("my-agent");
 *
 *   JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
 *       hp::g_log_level = hp::parse_log_level(options);
 *       auto& p = g_ctx.patch_vtable<execute_fn_t>(
 *           "libjvm", "__ZTV25VM_GC", "__ZN25VM_GC4doitEv", my_doit);
 *       if (!g_ctx.ok()) return JNI_ERR;
 *       g_orig_execute = p.orig;
 *       return JNI_OK;
 *   }
 */
struct AgentContext {
    explicit AgentContext(const char* name) : name_(name) { init_logging(); }

    ~AgentContext() {
        revert_all();
        for (int i = 0; i < npatch_; i++) { delete patches_[i]; patches_[i] = nullptr; }
        npatch_ = 0;
    }

    AgentContext(const AgentContext&)            = delete;
    AgentContext& operator=(const AgentContext&) = delete;
    AgentContext(AgentContext&&)            = delete;
    AgentContext& operator=(AgentContext&&) = delete;

    template<typename Fn>
    VtablePatch<Fn>& patch_vtable(const char* lib, const char* vtable_sym,
                                  const char* method_sym, Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_vtable: Fn must be a function pointer");
        auto* p = new VtablePatch<Fn>();
        bool ok = p->_init(lib, vtable_sym, method_sym, replacement);
        _register(p, ok, vtable_sym);
        return *p;
    }

    template<typename Fn>
    InlinePatch<Fn>& patch_inline(const char* lib, const char* sym, Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_inline: Fn must be a function pointer");
        auto* p = new InlinePatch<Fn>();
        bool ok = p->_init(lib, sym, replacement);
        _register(p, ok, sym);
        return *p;
    }

    InstanceVtablePatch& patch_instance_vtable(void* obj, int slot,
                                               void* replacement, int nslots = 64) {
        auto* p = new InstanceVtablePatch();
        bool ok = p->apply(obj, slot, replacement, nslots);
        _register(p, ok, "InstanceVtablePatch");
        return *p;
    }

    bool ok() const { return ok_; }
    std::string_view error_message() const { return error_msg_; }

    void revert_all() {
        for (int i = npatch_ - 1; i >= 0; i--) {
            if (patches_[i]) patches_[i]->revert_base();
        }
        HP_INFO("%s: %d patches reverted", name_, npatch_);
    }

private:
    static constexpr int kMaxPatches = 64;
    const char*          name_;
    bool                 ok_        = true;
    const char*          error_msg_ = "";
    detail::PatchBase*   patches_[kMaxPatches] = {};
    int                  npatch_    = 0;

    void _register(detail::PatchBase* p, bool patch_ok, const char* sym) {
        if (npatch_ < kMaxPatches) {
            patches_[npatch_++] = p;
        } else {
            HP_ERR("%s: patch limit (%d) exceeded for %s — patch will leak (programming error)",
                   name_, kMaxPatches, sym ? sym : "?");
            // Don't delete p — caller holds a reference to it. Intentional leak.
            // Mark context as failed.
            if (ok_) { ok_ = false; error_msg_ = sym ? sym : "limit exceeded"; }
            return;
        }
        if (!patch_ok && ok_) {
            ok_        = false;
            error_msg_ = sym ? sym : "unknown";
        }
    }
};

} // namespace hp

// ─────────────────────────────────────────────────────────────────────────────
// Patch inventory
// ─────────────────────────────────────────────────────────────────────────────

namespace hp {

/// Dump a summary of all currently active patches to the log at info level.
/// Call manually after AgentContext construction or from a diagnostic context.
/// SAFE to call from any thread.
inline void log_patch_inventory() {
    detail::PatchRegistry& r = detail::g_registry();

    // Copy records before logging — don't hold the lock during HP_INFO calls
    // (spdlog may acquire a mutex; holding our own mutex during that is fine
    // but taking a snapshot avoids holding it for the entire log loop).
    detail::PatchRecord snapshot[detail::kMaxRegistry];
    int snap_count = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        snap_count = r.count;
        for (int i = 0; i < snap_count; i++) snapshot[i] = r.entries[i];
    }

    HP_INFO("=== patch inventory ===");
    int active = 0;
    for (int i = 0; i < snap_count; i++) {
        const auto& e = snapshot[i];
        if (!e.active) continue;
        active++;
        const char* type_str =
            e.type == detail::PatchType::Vtable   ? "VtablePatch  " :
            e.type == detail::PatchType::Inline   ? "InlinePatch  " :
                                                    "InstancePatch";
        HP_INFO("  [%d] %s  %s  slot=%p orig=%p repl=%p",
                i, type_str, e.sym ? e.sym : "?", e.slot_ptr, e.orig_addr, e.repl_addr);
    }
    HP_INFO("=== %d active patches ===", active);
}

} // namespace hp
