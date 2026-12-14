/*
 * hotpatch.h — header-only library for hot-patching HotSpot JVM internals.
 *
 * Building blocks
 * ───────────────
 *  1. hp::find_symbol(lib, sym)       — locate private symbols at runtime
 *  2. hp::make_writable / restore_protection
 *                                     — page-protection primitives
 *  3. hp::SlotSpec                    — descriptor for a virtual dispatch slot
 *     hp::VtableSlot                  — legacy descriptor (mangled names)
 *     hp::VtableSlotCandidates<N>     — N alternative (vtable, method) pairs for cross-JDK compat
 *     hp::find_vtable_slot(spec)      — resolve slot index by scanning the vtable
 *     hp::make_vtable_sym(class_name) — build Itanium-mangled vtable symbol at runtime
 *     hp::scan_vtable_base(...)       — low-level scan helper (for testing)
 *     hp::vtable_nslots(lib, sym)     — measure vtable entry count from loaded image
 *     hp::demangle(sym)               — Itanium demangler (abi::__cxa_demangle wrapper)
 *     hp::FnSpec                      — descriptor for a non-virtual function (no mangling needed)
 *     hp::find_fn_by_demangled(spec)  — locate a non-virtual function by demangled name
 *  4. hp::AgentContext                — RAII patch factory; owns and reverts all patches
 *     ag.patch_vtable(HP_SLOT(...), fn)  — patch a shared vtable slot (all instances)
 *     ag.patch_inline(HP_FN(...), fn)    — overwrite a non-virtual function (no mangling needed)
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
 *      using DoitFn = void(*)(void*);
 *      auto& p = g_ctx.patch_vtable(HP_SLOT(ClassName, doit), (DoitFn)my_doit_hook);
 *      auto& q = g_ctx.patch_inline(HP_FN(SomeClass, close), my_close_hook);
 *      if (!g_ctx.ok()) {
 *          fprintf(stderr, "hotpatch failed: %s\n", g_ctx.error_message().data());
 *          return JNI_ERR;
 *      }
 *      g_orig_doit = p.orig;
 *
 *      jvmtiEventCallbacks cbs{};
 *      cbs.VMDeath = [](jvmtiEnv*, JNIEnv*) { g_ctx.revert_all(); };
 *      if (!hp::setup_events(jvmti, "my-agent", cbs, {JVMTI_EVENT_VM_DEATH}))
 *          return JNI_ERR;   // checked JVMTI glue, see hotpatch_jni.h
 *      return JNI_OK;
 *  }
 *
 * HP_SLOT macros (virtual dispatch)
 * ──────────────────────────────────
 *  HP_SLOT(ClassName, method)           — libjvm, match first overload
 *  HP_SLOT_ARGS(ClassName, method, ...) — libjvm, disambiguate by arg types
 *  HP_SLOT_IN(lib, ClassName, method)   — explicit library (for non-libjvm targets)
 *
 * HP_FN macros (non-virtual / inline-patch)
 * ──────────────────────────────────────────
 *  HP_FN(ClassName, method)             — libjvm, locate by demangled name
 *  HP_FN_IN(lib, ClassName, method)     — explicit library
 *
 * Per-instance vtable patch (InstanceVtablePatch)
 * ─────────────────────────────────────────────────
 *  hp::InstanceVtablePatch p;
 *  p.prepare(obj_ptr, HP_SLOT(MyClass, vfunc));  // auto-sizes from class vtable
 *  p.patch_slot(HP_SLOT(MyClass, vfunc), (void*)my_hook);
 *  p.commit(obj_ptr);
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
 *  • Vtable slot numbers change between JDK versions — use HP_SLOT() macros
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
#include <atomic>
#include <mutex>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <cxxabi.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <libkern/OSCacheControl.h>
#include <dlfcn.h>
#include <sys/mman.h> // mmap/mprotect (exec pages)
#else
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>    // open (find_local_symbol)
#include <link.h>     // dl_iterate_phdr, ElfW
#include <sys/mman.h> // mprotect, PROT_*
#include <sys/stat.h> // fstat (find_local_symbol)
#include <unistd.h>
#include <cerrno> // errno (mprotect/mmap error paths)
#endif

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

// Full memory barrier: publish prior stores (e.g. patched table cells) before later ones.
#ifndef HP_FULL_BARRIER
#if defined(__aarch64__)
#define HP_FULL_BARRIER() __asm__ volatile("dmb ish" ::: "memory")
#else
#define HP_FULL_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif
#endif

namespace hp {

// ─────────────────────────────────────────────────────────────────────────────
// Logging
// ─────────────────────────────────────────────────────────────────────────────

// Per-translation-unit log level.  Set via hp::g_log_level = N or parse_log_level().
static int g_log_level = 1; // 0=errors 1=info 2=debug

// While true, find_local_symbol() stays silent about not-found misses.
// Used by legacy quiet wrappers in single-threaded startup paths.
static bool g_find_symbol_quiet = false;

// ─────────────────────────────────────────────────────────────────────────────
// Named symbol constants.  Hard rule (AGENTS.md): symbol strings must never
// appear as raw literals at call sites — declare each symbol ONCE with
// HP_MANGLE / HP_CSYM, put the demangled meaning in a comment next to the
// declaration, and pass the constant.  Symbols shared by more than one agent
// live in hp::syms below; agent-specific ones go at the top of the agent's
// translation unit.
//
// Keep the literal byte-identical to the working form — find_symbol() strips
// exactly one leading underscore from the query, so "__Z…" and "_Z…" are
// DIFFERENT probes on some platforms.  Never "normalize" an existing working
// literal when naming it.
// ─────────────────────────────────────────────────────────────────────────────

namespace detail {
// Itanium-mangled names start with _Z (ELF) or __Z (Mach-O prepends '_').
constexpr bool is_itanium_mangled(const char* s) {
    return s[0] == '_' && (s[1] == 'Z' || (s[1] == '_' && s[2] == 'Z'));
}
} // namespace detail

// Typed wrapper for Itanium-mangled symbols.
// Validation happens when resolving through find_symbol(..., MangledSymbol, ...).
struct MangledSymbol {
    const char* literal;

    constexpr operator const char*() const { return literal; }
};

inline constexpr MangledSymbol mangle(const char* literal) {
    return MangledSymbol{literal};
}

// Typed wrapper for class-name-based vtable symbols.
// Resolved at lookup time via make_vtable_sym("ClassName").
struct VtableSymbol {
    const char* class_name;
};

inline constexpr VtableSymbol vtable_symbol(const char* class_name) {
    return VtableSymbol{class_name};
}

// Compatibility macro for existing call sites.
// New code may use: inline constexpr hp::MangledSymbol sym = hp::mangle("__Z...");
#define HP_MANGLE(ident, literal)                                                                  \
    inline constexpr hp::MangledSymbol ident = hp::mangle(literal);                                \
    static_assert(hp::detail::is_itanium_mangled(literal),                                         \
                  #ident " must be an Itanium-mangled symbol (_Z.../__Z...)")

/// Name a plain (unmangled) library symbol, e.g. a C or JNI export:
///   HP_CSYM(tty, "_tty");  // ::tty
#define HP_CSYM(ident, literal) inline constexpr const char* ident = literal

// JVM/library symbols used by more than one agent.
namespace syms {
HP_CSYM(tty, "_tty");             // ::tty — unified logging outputStream*
HP_CSYM(jvm_gc_macho, "_JVM_GC"); // JVM_GC() — Mach-O form
HP_CSYM(jvm_gc, "JVM_GC");        // JVM_GC() — ELF form
HP_MANGLE(universe_collected_heap,
          "__ZN8Universe14_collectedHeapE"); // Universe::_collectedHeap
HP_MANGLE(g1_collected_heap_vtable,
          "__ZTV15G1CollectedHeap");      // vtable for G1CollectedHeap
HP_CSYM(vmstructs, "_gHotSpotVMStructs"); // gHotSpotVMStructs table
HP_CSYM(vmstructs_entry_stride,
        "_gHotSpotVMStructEntryArrayStride"); // VMStruct entry array stride
HP_CSYM(vmstructs_type_name_offset,
        "_gHotSpotVMStructEntryTypeNameOffset"); // VMStructEntry::typeName field offset
HP_CSYM(vmstructs_field_name_offset,
        "_gHotSpotVMStructEntryFieldNameOffset"); // VMStructEntry::fieldName field offset
HP_CSYM(vmstructs_offset_offset,
        "_gHotSpotVMStructEntryOffsetOffset"); // VMStructEntry::offset field offset

// Itanium vtable-symbol prefix fragment used by make_vtable_sym().
inline constexpr const char* vtable_prefix = "__ZTV";
} // namespace syms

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
        if (strstr(options, "quiet")) return 0;
        if (strstr(options, "verbose")) return 2;
        if (strstr(options, "trace")) return 3;
    }
    const char* env = getenv("HOTPATCH_LOG");
    if (env) {
        if (strcmp(env, "error") == 0 || strcmp(env, "warn") == 0) return 0;
        if (strcmp(env, "info") == 0) return 1;
        if (strcmp(env, "debug") == 0) return 2;
        if (strcmp(env, "trace") == 0) return 3;
    }
    return 1; // default: info
}

/**
 * is_log_keyword(options)
 *
 * True only when the *entire* options string is exactly one log-level keyword
 * ("quiet", "verbose", "trace", or the empty string).  Unlike parse_log_level
 * (which uses substring matching), this is a whole-string match, so a payload
 * option that merely *contains* a keyword — e.g. the thread-namer target name
 * "quiet-worker" — is not misclassified as a log flag.  Agents whose option
 * string doubles as a free-form payload use this to decide whether the string
 * is a real payload or just a log directive.
 */
inline bool is_log_keyword(const char* options) {
    if (!options) return false;
    return strcmp(options, "quiet") == 0 || strcmp(options, "verbose") == 0 ||
           strcmp(options, "trace") == 0;
}

} // namespace hp

// Logging macros — usable anywhere after this header is included.
// Use HP_INFO / HP_ERR / HP_DBG instead of raw fprintf(stderr, ...) in agents.
#define HP_ERR(fmt, ...)                                                                           \
    do {                                                                                           \
        if (hp::g_log_level >= 0) fprintf(stderr, "[hotpatch] ERR  " fmt "\n", ##__VA_ARGS__);     \
    } while (0)
#define HP_INFO(fmt, ...)                                                                          \
    do {                                                                                           \
        if (hp::g_log_level >= 1) fprintf(stderr, "[hotpatch] " fmt "\n", ##__VA_ARGS__);          \
    } while (0)
#define HP_DBG(fmt, ...)                                                                           \
    do {                                                                                           \
        if (hp::g_log_level >= 2) fprintf(stderr, "[hotpatch] DBG  " fmt "\n", ##__VA_ARGS__);     \
    } while (0)
#define HP_TRACE(fmt, ...)                                                                         \
    do {                                                                                           \
        if (hp::g_log_level >= 3) fprintf(stderr, "[hotpatch] TRACE " fmt "\n", ##__VA_ARGS__);    \
    } while (0)

// Under HP_USE_SPDLOG the HP_* macros below route through hp::format_printf,
// so printf-style verbs (%s/%d/%p) work identically on both backends.
// fmt-style "{}" is NOT supported — it would print literally.  Always write
// printf-style format strings at HP_* call sites, on either backend.
#ifdef HP_USE_SPDLOG
// Override the fprintf macros with spdlog calls when HP_USE_SPDLOG is defined.
// spdlog must be on the include path (provided by the CMake build).
#undef HP_ERR
#undef HP_INFO
#undef HP_DBG
#undef HP_TRACE
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/stdout_color_sinks.h>

namespace hp {
inline std::string vformat_printf(const char* fmt, va_list ap) {
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int needed = vsnprintf(nullptr, 0, fmt, ap_copy);
    va_end(ap_copy);
    if (needed < 0) return std::string(fmt ? fmt : "");
    std::vector<char> buf(static_cast<size_t>(needed) + 1);
    vsnprintf(buf.data(), buf.size(), fmt, ap);
    return std::string(buf.data(), static_cast<size_t>(needed));
}

inline std::string format_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::string out = vformat_printf(fmt, ap);
    va_end(ap);
    return out;
}
} // namespace hp

#define HP_ERR(fmt, ...)                                                                           \
    do {                                                                                           \
        auto _l = spdlog::get("hotpatch");                                                         \
        if (_l) _l->error("{}", hp::format_printf(fmt, ##__VA_ARGS__));                            \
    } while (0)
#define HP_INFO(fmt, ...)                                                                          \
    do {                                                                                           \
        auto _l = spdlog::get("hotpatch");                                                         \
        if (_l) _l->info("{}", hp::format_printf(fmt, ##__VA_ARGS__));                             \
    } while (0)
#define HP_DBG(fmt, ...)                                                                           \
    do {                                                                                           \
        auto _l = spdlog::get("hotpatch");                                                         \
        if (_l) _l->debug("{}", hp::format_printf(fmt, ##__VA_ARGS__));                            \
    } while (0)
#define HP_TRACE(fmt, ...)                                                                         \
    do {                                                                                           \
        auto _l = spdlog::get("hotpatch");                                                         \
        if (_l) _l->trace("{}", hp::format_printf(fmt, ##__VA_ARGS__));                            \
    } while (0)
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
                spdlog::level::level_enum lvl = g_log_level == 0   ? spdlog::level::err
                                                : g_log_level == 1 ? spdlog::level::info
                                                : g_log_level == 2 ? spdlog::level::debug
                                                                   : spdlog::level::trace;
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

static constexpr int kSymCacheCapacity = 512;   // must be power-of-two
static constexpr uintptr_t kSymNotFoundVal = 1; // non-null sentinel for "searched, absent"

struct SymCacheEntry {
    uint64_t key_hash; // 0 = empty slot
    void* result;      // HP_SYM_NOT_FOUND or real address
};

static SymCacheEntry g_sym_cache[kSymCacheCapacity];

// FNV-1a 64-bit hash over a null-terminated string.
inline uint64_t fnv1a(const char* s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

// Combine two hashes into one non-zero key (0 is the empty sentinel).
inline uint64_t sym_key(const char* lib, const char* sym) {
    uint64_t h = fnv1a(lib) ^ (fnv1a(sym) * 2654435761ULL);
    return h == 0 ? 1 : h; // 0 is reserved for "empty"
}

// Returns pointer to the cache slot for this key (found or first empty).
inline SymCacheEntry* sym_cache_probe(uint64_t key) {
    uint32_t idx = (uint32_t)(key & (kSymCacheCapacity - 1));
    for (int probe = 0; probe < kSymCacheCapacity; probe++) {
        SymCacheEntry* e = &g_sym_cache[(idx + probe) & (kSymCacheCapacity - 1)];
        if (e->key_hash == 0 || e->key_hash == key) return e;
    }
    return nullptr; // table full — should never happen at <25% load
}

// Returns true if the page containing `addr` is readable.
inline bool is_readable(const void* addr) {
#ifdef __APPLE__
    vm_address_t a = (vm_address_t)addr;
    vm_size_t sz = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = vm_region_64(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &cnt, &obj);
    return kr == KERN_SUCCESS && a <= (vm_address_t)addr // region starts at or before addr
           && (info.protection & VM_PROT_READ);
#else
    // Note: mincore() vec & 1 tests page residency (in RAM), not read permission.
    // A mapped-but-unfaulted page returns false (false negative).
    // For vtable scanning this is acceptable: JVM vtables are always resident.
    unsigned char vec = 0;
    return mincore((void*)((uintptr_t)addr & ~4095UL), 4096, &vec) == 0 && (vec & 1);
#endif
}

// ── x86_64 instruction length decoder ────────────────────────────────────────
//
// Minimal decoder used by InlinePatch to find a clean instruction boundary at
// or past byte N so the bounce stub's resume jump points to a valid opcode.
// Only needs to be correct for the first ~32 bytes of any function we might
// patch; instructions beyond 15 bytes don't exist in real code.
//
// Returns the total decoded length, or 0 if decoding fails.
// If `rip_disp_off` is non-null it receives the byte offset of a RIP-relative
// disp32 inside the instruction (ModRM mod=00 rm=101), or -1 if there is none.

#if defined(__x86_64__)
namespace x86 {

inline int insn_len(const uint8_t* p, int remaining, int* rip_disp_off = nullptr) {
    if (rip_disp_off) *rip_disp_off = -1;
    if (remaining <= 0) return 0;
    int off = 0;

    // Legacy prefixes (groups 1-4)
    for (int np = 0; np < 4 && off < remaining; np++) {
        uint8_t b = p[off];
        if (b == 0xF0 || b == 0xF2 || b == 0xF3 ||                                        // group 1
            b == 0x2E || b == 0x36 || b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65 || // group 2
            b == 0x66 ||                                                                  // group 3
            b == 0x67) {                                                                  // group 4
            off++;
        } else {
            break;
        }
    }

    // REX prefix (40-4F)
    bool rex_w = false;
    if (off < remaining && (p[off] & 0xF0) == 0x40) {
        rex_w = (p[off] & 0x08) != 0;
        off++;
    }

    if (off >= remaining) return 0;

    uint8_t opc = p[off++];

    // Two-byte opcode escape
    bool two_byte = false;
    if (opc == 0x0F) {
        if (off >= remaining) return 0;
        opc = p[off++];
        two_byte = true;
    }

    // Decode ModRM-based instructions
    // Returns modRM size (modRM byte + SIB + disp), or -1 if no ModRM
    auto modrm_size = [&]() -> int {
        if (off >= remaining) return -1;
        uint8_t modrm = p[off];
        int mod = (modrm >> 6) & 3;
        int rm = modrm & 7;
        int sz = 1; // ModRM byte
        off++;

        if (mod == 3) {
            // register direct
        } else {
            // SIB?
            if (rm == 4) { // SIB present
                if (off >= remaining) return -1;
                off++;
                sz++;
                // SIB base == 5 with mod==0 => 4-byte disp
                if (mod == 0 && (p[off - 1] & 7) == 5) {
                    sz += 4;
                    off += 4;
                }
            }
            if (mod == 0 && rm == 5) {
                if (rip_disp_off) *rip_disp_off = off;
                sz += 4;
                off += 4; // RIP-relative disp32
            } else if (mod == 1) {
                sz += 1;
                off += 1;
            } else if (mod == 2) {
                sz += 4;
                off += 4;
            }
        }
        return sz;
    };

    if (!two_byte) {
        switch (opc) {
        // 1-byte instructions (no operands)
        case 0x50:
        case 0x51:
        case 0x52:
        case 0x53:
        case 0x54:
        case 0x55:
        case 0x56:
        case 0x57: // push reg
        case 0x58:
        case 0x59:
        case 0x5A:
        case 0x5B:
        case 0x5C:
        case 0x5D:
        case 0x5E:
        case 0x5F: // pop reg
        case 0x90: // NOP
        case 0xC3:
        case 0xCB: // ret
        case 0xF3: // actually a prefix handled above, but guard
        case 0x9C:
        case 0x9D: // pushf/popf
            return off;

        // endbr64 (F3 0F 1E FA) — should be handled as prefix+... but
        // 0xF3 is consumed as prefix, then 0x0F starts two-byte path.
        // Special-case here just in case prefix loop didn't get it:
        case 0x1E:
            // If preceded by F3 0F, this is endbr64 = 4 bytes total
            // At this point off already consumed the 0x1E
            // Check the next byte: endbr64 has 0xFA after 0x1E
            if (off < remaining && p[off] == 0xFA) {
                off++;
                return off;
            }
            // else just the 1-byte form (unlikely in practice)
            return off;

        // 1-byte immediate
        case 0x6A: // push imm8
        case 0xEB: // jmp rel8
        case 0x70:
        case 0x71:
        case 0x72:
        case 0x73:
        case 0x74:
        case 0x75:
        case 0x76:
        case 0x77:
        case 0x78:
        case 0x79:
        case 0x7A:
        case 0x7B:
        case 0x7C:
        case 0x7D:
        case 0x7E:
        case 0x7F: // jcc rel8
        case 0xE0:
        case 0xE1:
        case 0xE2:
        case 0xE3: // loop/jcxz
            off += 1;
            return off;

        // 4-byte immediate (or 8 with REX.W)
        case 0xE8: // call rel32
        case 0xE9: // jmp rel32
            off += 4;
            return off;

        // 4-byte immediate (no REX scaling)
        case 0x68: // push imm32
            off += 4;
            return off;

        // MOV reg, imm (B8-BF)
        case 0xB8:
        case 0xB9:
        case 0xBA:
        case 0xBB:
        case 0xBC:
        case 0xBD:
        case 0xBE:
        case 0xBF:
            off += rex_w ? 8 : 4;
            return off;

        // MOV AL/AX/EAX/RAX, moffs (A0-A3), MOV moffs, AL/... (A2-A3)
        case 0xA0:
        case 0xA1:
        case 0xA2:
        case 0xA3:
            off += 8;
            return off; // 64-bit moffs

        // Arithmetic group (80-83)
        case 0x80: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            off += 1;
            return off;
        } // imm8
        case 0x81: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            off += rex_w ? 4 : 4;
            return off;
        } // imm32
        case 0x83: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            off += 1;
            return off;
        } // imm8

        // MOV r/m, r  /  MOV r, r/m (88-8B)
        case 0x88:
        case 0x89:
        case 0x8A:
        case 0x8B: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            return off;
        }

        // Arithmetic op r/m, r  (00-3B pattern: 6 opcodes × 6 ops)
        case 0x00:
        case 0x01:
        case 0x02:
        case 0x03:
        case 0x04:
        case 0x05: // ADD
        case 0x08:
        case 0x09:
        case 0x0A:
        case 0x0B:
        case 0x0C:
        case 0x0D: // OR
        case 0x10:
        case 0x11:
        case 0x12:
        case 0x13:
        case 0x14:
        case 0x15: // ADC
        case 0x18:
        case 0x19:
        case 0x1A:
        case 0x1B:
        case 0x1C:
        case 0x1D: // SBB
        case 0x20:
        case 0x21:
        case 0x22:
        case 0x23:
        case 0x24:
        case 0x25: // AND
        case 0x28:
        case 0x29:
        case 0x2A:
        case 0x2B:
        case 0x2C:
        case 0x2D: // SUB
        case 0x30:
        case 0x31:
        case 0x32:
        case 0x33:
        case 0x34:
        case 0x35: // XOR
        case 0x38:
        case 0x39:
        case 0x3A:
        case 0x3B:
        case 0x3C:
        case 0x3D: // CMP
        {
            // *04 and *05 forms take no ModRM (AL/rAX, imm)
            uint8_t lo = opc & 7;
            if (lo == 4) {
                off += 1;
                return off;
            } // imm8
            if (lo == 5) {
                off += rex_w ? 8 : 4;
                return off;
            } // imm32/64
            int ms = modrm_size();
            if (ms < 0) return 0;
            return off;
        }

        // MOV r/m, imm (C6=byte, C7=word/dword/qword)
        case 0xC6: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            off += 1;
            return off;
        }
        case 0xC7: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            off += 4;
            return off;
        }

        // LEA r, m
        case 0x8D: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            return off;
        }

        // CALL/JMP r/m (FF /2 and FF /4)
        case 0xFF: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            return off;
        }

        // TEST r/m (84, 85), XCHG (86, 87)
        case 0x84:
        case 0x85:
        case 0x86:
        case 0x87: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            return off;
        }

        // PUSH/POP ES/CS/SS/DS (legacy 16-bit, 1 byte in 64-bit mode)
        // SUB rsp, imm is C7 /5 already handled; also 48 83 EC xx
        case 0x48: // already consumed as REX above normally; defensive
            return 0;

        default:
            return 0; // unknown
        }
    } else {
        // Two-byte opcodes (0F xx)
        switch (opc) {
        // Jcc rel32 (0F 80-8F)
        case 0x80:
        case 0x81:
        case 0x82:
        case 0x83:
        case 0x84:
        case 0x85:
        case 0x86:
        case 0x87:
        case 0x88:
        case 0x89:
        case 0x8A:
        case 0x8B:
        case 0x8C:
        case 0x8D:
        case 0x8E:
        case 0x8F:
            off += 4;
            return off;

        // MOVZX/MOVSX (0F B6/B7/BE/BF)
        case 0xB6:
        case 0xB7:
        case 0xBE:
        case 0xBF: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            return off;
        }

        // endbr64: 0F 1E FA (but we consume 0F as two_byte, then 0x1E here)
        case 0x1E:
            if (off < remaining && p[off] == 0xFA) {
                off++;
                return off;
            }
            return off;

        // IMUL r, r/m (0F AF)
        case 0xAF: {
            int ms = modrm_size();
            if (ms < 0) return 0;
            return off;
        }

        // MOV r, cr/dr etc.: rarely in user code, skip
        default:
            return 0;
        }
    }
}

// Find the smallest N >= min_bytes such that N is on an instruction boundary.
// Decodes instructions starting at p[0] until the cumulative decoded length >= min_bytes.
// Returns N (1..max_bytes), or 0 if decoding fails before reaching min_bytes.
inline int insn_boundary(const uint8_t* p, int min_bytes, int max_bytes = 32) {
    int pos = 0;
    while (pos < min_bytes) {
        int len = insn_len(p + pos, max_bytes - pos);
        if (len <= 0) return 0; // decode failure
        pos += len;
        if (pos > max_bytes) return 0; // went too far
    }
    return pos;
}

// Copy the `len` bytes of whole instructions at `src` (originally located at
// `src_addr`) to `dst` (which will execute at `dst_addr`), rewriting every
// PC-relative operand so it still reaches the same absolute target.
//
// The bounce page is mmap'd wherever the kernel likes, which is usually far
// more than ±2 GiB from libjvm, so a rel32 that no longer fits is rewritten to
// an absolute form:
//   call rel32 → call [rip+2]; jmp +8; .quad target          (16 bytes)
//   jmp  rel32 / jmp rel8 → jmp [rip+0]; .quad target         (14 bytes)
//   jcc  rel8/rel32 → j!cc +14; jmp [rip+0]; .quad target     (16 bytes)
// RIP-relative memory operands (e.g. `mov rax, [rip+x]`) are re-based when the
// new displacement fits in 32 bits; otherwise relocation fails, because such
// an instruction cannot be expressed at the new address.
//
// Returns bytes written to dst, or -1 on any failure (undecodable
// instruction, unrelocatable RIP-relative operand, or dst_cap exceeded).
inline int relocate_insns(const uint8_t* src, uintptr_t src_addr, uint8_t* dst, uintptr_t dst_addr,
                          int len, int dst_cap) {
    auto fits_rel32 = [](int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; };
    auto put32 = [](uint8_t* at, int32_t v) { memcpy(at, &v, 4); };
    auto put64 = [](uint8_t* at, uint64_t v) { memcpy(at, &v, 8); };

    int si = 0, di = 0;
    while (si < len) {
        const uint8_t* in = src + si;
        int rip_off = -1;
        int ilen = insn_len(in, len - si, &rip_off);
        if (ilen <= 0 || si + ilen > len) return -1;
        const uintptr_t next_src = src_addr + si + ilen; // RIP after this insn

        // Branches with a PC-relative target.  Only the unprefixed forms occur
        // in compiler-generated prologues; prefixed variants fall through to
        // the verbatim copy below only if they are not PC-relative.
        uint8_t op = in[0];
        bool is_call = op == 0xE8;
        bool is_jmp32 = op == 0xE9, is_jmp8 = op == 0xEB;
        bool is_jcc8 = op >= 0x70 && op <= 0x7F;
        bool is_jcc32 = op == 0x0F && ilen == 6 && in[1] >= 0x80 && in[1] <= 0x8F;
        if (is_call || is_jmp32 || is_jmp8 || is_jcc8 || is_jcc32) {
            int64_t rel = (is_jmp8 || is_jcc8)
                              ? (int8_t)in[1]
                              : (int32_t)(in[ilen - 4] | in[ilen - 3] << 8 | in[ilen - 2] << 16 |
                                          (uint32_t)in[ilen - 1] << 24);
            uintptr_t target = next_src + rel;
            uint8_t cc = is_jcc8 ? (op & 0x0F) : is_jcc32 ? (in[1] & 0x0F) : 0;

            // Preferred: the rel32 form, if the target is still in range.
            int near_len = is_call || is_jmp32 || is_jmp8 ? 5 : 6;
            int64_t near_rel = (int64_t)target - (int64_t)(dst_addr + di + near_len);
            if (fits_rel32(near_rel)) {
                if (di + near_len > dst_cap) return -1;
                if (is_call || is_jmp32 || is_jmp8) {
                    dst[di] = is_call ? 0xE8 : 0xE9;
                } else {
                    dst[di] = 0x0F;
                    dst[di + 1] = 0x80 | cc;
                }
                put32(dst + di + near_len - 4, (int32_t)near_rel);
                di += near_len;
            } else if (is_call) {
                if (di + 16 > dst_cap) return -1;
                const uint8_t seq[8] = {0xFF, 0x15, 0x02, 0, 0, 0, 0xEB, 0x08};
                memcpy(dst + di, seq, 8); // call [rip+2]; jmp over the literal
                put64(dst + di + 8, target);
                di += 16;
            } else if (is_jmp32 || is_jmp8) {
                if (di + 14 > dst_cap) return -1;
                const uint8_t seq[6] = {0xFF, 0x25, 0, 0, 0, 0}; // jmp [rip+0]
                memcpy(dst + di, seq, 6);
                put64(dst + di + 6, target);
                di += 14;
            } else { // conditional: skip the absolute jump when cc is false
                if (di + 16 > dst_cap) return -1;
                const uint8_t seq[8] = {(uint8_t)(0x70 | (cc ^ 1)), 14, 0xFF, 0x25, 0, 0, 0, 0};
                memcpy(dst + di, seq, 8);
                put64(dst + di + 8, target);
                di += 16;
            }
            si += ilen;
            continue;
        }

        // Everything else is copied verbatim, re-basing a RIP-relative disp32.
        if (di + ilen > dst_cap) return -1;
        memcpy(dst + di, in, ilen);
        if (rip_off >= 0) {
            int32_t disp;
            memcpy(&disp, in + rip_off, 4);
            uintptr_t target = next_src + disp;
            int64_t new_disp = (int64_t)target - (int64_t)(dst_addr + di + ilen);
            if (!fits_rel32(new_disp)) return -1;
            put32(dst + di + rip_off, (int32_t)new_disp);
        }
        di += ilen;
        si += ilen;
    }
    return di;
}

} // namespace x86
#endif // __x86_64__

} // namespace detail

// Clear the symbol cache (useful in tests or after dlopen/dlclose).
inline void clear_symbol_cache() {
    memset(detail::g_sym_cache, 0, sizeof(detail::g_sym_cache));
}

/*
 * find_symbol(lib_substr, sym_name)
 *
 * Walk all loaded Mach-O and ELF images whose path contains lib_substr and find the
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
/* find_symbol_quiet — probe for a symbol that may legitimately be absent
 * (e.g. dead-stripped vtables on some JDK builds).  Identical to
 * find_symbol(..., quiet_not_found=true).
 * Kept for compatibility with existing call sites. */
inline void* find_symbol_quiet(const char* lib_substr, const char* sym_name);
inline void* find_symbol(const char* lib_substr, const char* sym_name,
                         bool quiet_not_found = false);
inline void* find_symbol(const char* lib_substr, VtableSymbol sym, bool quiet_not_found = false);

inline void* find_symbol(const char* lib_substr, MangledSymbol sym, bool quiet_not_found = false) {
    if (!sym.literal) {
        if (!quiet_not_found) HP_ERR("find_symbol: null MangledSymbol literal");
        return nullptr;
    }
    if (!detail::is_itanium_mangled(sym.literal)) {
        if (!quiet_not_found)
            HP_ERR("find_symbol: '%s' is not an Itanium-mangled symbol (_Z.../__Z...)",
                   sym.literal);
        return nullptr;
    }
    return find_symbol(lib_substr, sym.literal, quiet_not_found);
}

inline void* find_symbol(const char* lib_substr, const char* sym_name, bool quiet_not_found) {
    if (!lib_substr || !sym_name) {
        HP_ERR("find_symbol: null argument (lib=%s sym=%s)", lib_substr ? lib_substr : "null",
               sym_name ? sym_name : "null");
        return nullptr;
    }
    // Cache lookup — O(1) on hit, full scan on miss.
    uint64_t cache_key = detail::sym_key(lib_substr, sym_name);
    detail::SymCacheEntry* slot = detail::sym_cache_probe(cache_key);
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

        const load_command* lc = (const load_command*)((char*)mh + sizeof(mach_header_64));
        const symtab_command* symtab = nullptr;
        const segment_command_64* linkedit = nullptr;

        for (uint32_t j = 0; j < mh->ncmds; j++) {
            if (lc->cmdsize == 0) break; // guard against malformed binary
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
        const char* link_base = (const char*)((uintptr_t)linkedit->vmaddr + (uintptr_t)slide -
                                              (uintptr_t)linkedit->fileoff);

        // Sanity: symtab and strtab must fall within __LINKEDIT's mapped range.
        uintptr_t le_start = (uintptr_t)linkedit->vmaddr + (uintptr_t)slide;
        uintptr_t le_end = le_start + linkedit->vmsize;

        const nlist_64* syms_ptr = (const nlist_64*)(link_base + symtab->symoff);
        const char* strtab = link_base + symtab->stroff;

        if ((uintptr_t)syms_ptr < le_start || (uintptr_t)syms_ptr >= le_end) return nullptr;
        if ((uintptr_t)strtab < le_start || (uintptr_t)strtab >= le_end) return nullptr;

        // Upper bound on valid string table index.
        uint32_t strtab_size = (uint32_t)(le_end - (uintptr_t)strtab);

        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const nlist_64& s = syms_ptr[k];
            // Skip stab debug entries (N_STAB = 0xe0), undefined symbols, and
            // symbols with no section (absolute / common).
            if ((s.n_type & 0xe0) != 0) continue;       // stab
            if (s.n_sect == NO_SECT) continue;          // undefined or absolute
            if (s.n_un.n_strx >= strtab_size) continue; // corrupt string offset
            const char* sname = strtab + s.n_un.n_strx;
            if (sname[0] == '_') sname++;
            if (strcmp(sname, want) == 0) return (void*)((uintptr_t)s.n_value + (uintptr_t)slide);
        }
        return nullptr;
    };

    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char* name = _dyld_get_image_name(i);
        if (!name || !strstr(name, lib_substr)) continue;

        intptr_t slide = _dyld_get_image_vmaddr_slide(i);
        const mach_header_64* mh = (const mach_header_64*)_dyld_get_image_header(i);

        result = scan_macho(mh, slide);
        if (result) {
            goto found;
        }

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
                    if (result) {
                        goto found;
                    }
                }
            }
            lc = (const load_command*)((char*)lc + lc->cmdsize);
        }
    }
    goto not_found;
found:;
#else
    // ELF path: walk loaded shared objects via dl_iterate_phdr,
    // then scan DT_GNU_HASH / DT_SYMTAB for the symbol.
    struct FindCtx {
        const char* lib_substr;
        const char* want;
        void* result;
    };

    FindCtx ctx{lib_substr, want, nullptr};

    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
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

            const ElfW(Sym)* symtab = nullptr;
            const char* strtab = nullptr;
            const uint32_t* gnu_hash = nullptr;
            ElfW(Xword) strsz = 0;

            for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
                switch (d->d_tag) {
                case DT_SYMTAB:
                    symtab = (const ElfW(Sym)*)d->d_un.d_ptr;
                    break;
                case DT_STRTAB:
                    strtab = (const char*)d->d_un.d_ptr;
                    break;
                case DT_STRSZ:
                    strsz = d->d_un.d_val;
                    break;
                case DT_GNU_HASH:
                    gnu_hash = (const uint32_t*)d->d_un.d_ptr;
                    break;
                default:
                    break;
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
            uint32_t nbuckets = gnu_hash[0];
            uint32_t symoffset = gnu_hash[1];  // first symbol index with a hash entry
            uint32_t bloom_size = gnu_hash[2]; // number of bloom filter words
            const uint32_t* buckets = gnu_hash + 4 + bloom_size * (sizeof(ElfW(Addr)) / 4);
            const uint32_t* chains = buckets + nbuckets;

            // Derive the total number of hashed symbols by walking every chain
            // to find the highest index used.  Bound the walk at a generous cap
            // to prevent runaway on a malformed table.
            static constexpr uint32_t kMaxSyms = 1u << 20; // 1M symbols — safe upper bound
            uint32_t max_idx = symoffset;
            for (uint32_t b = 0; b < nbuckets; b++) {
                uint32_t idx = buckets[b];
                if (idx == 0 || idx < symoffset) continue;
                while (idx < kMaxSyms) {
                    uint32_t h = chains[idx - symoffset];
                    if (idx > max_idx) max_idx = idx;
                    if (h & 1) break; // end of chain
                    idx++;
                }
            }
            uint32_t nsyms = max_idx + 1; // inclusive upper bound

            for (uint32_t idx = symoffset; idx < nsyms; idx++) {
                const ElfW(Sym) & sym = symtab[idx];
                if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
                if (strsz > 0 && sym.st_name >= (uint32_t)strsz) continue; // corrupt
                const char* sname = strtab + sym.st_name;
                if (strcmp(sname, c->want) == 0) {
                    c->result = (void*)(info->dlpi_addr + sym.st_value);
                    return 1; // stop iteration
                }
            }

            // Fallback: open the .so file from disk and scan its static SHT_SYMTAB
            // for LOCAL/HIDDEN symbols not visible in the dynamic symbol table
            // (e.g. vtable symbols in libjvm.so which are LOCAL HIDDEN on Linux ELF).
            // Section headers are not guaranteed to be mapped in memory, so we read
            // the file directly.
            {
                const char* path = info->dlpi_name;
                if (!path || !*path) return 0;
                HP_DBG("find_symbol: disk scan '%s' for '%s'", path, c->want);
                int fd = open(path, O_RDONLY | O_CLOEXEC);
                if (fd < 0) return 0;
                ElfW(Ehdr) ehdr;
                if (read(fd, &ehdr, sizeof(ehdr)) != (ssize_t)sizeof(ehdr) ||
                    ehdr.e_ident[EI_MAG0] != ELFMAG0 || ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
                    ehdr.e_shoff == 0 || ehdr.e_shnum == 0 ||
                    ehdr.e_shentsize != sizeof(ElfW(Shdr))) {
                    close(fd);
                    return 0;
                }
                std::vector<ElfW(Shdr)> shdrs(ehdr.e_shnum);
                if (pread(fd, shdrs.data(), ehdr.e_shnum * sizeof(ElfW(Shdr)),
                          (off_t)ehdr.e_shoff) != (ssize_t)(ehdr.e_shnum * sizeof(ElfW(Shdr)))) {
                    close(fd);
                    return 0;
                }
                for (ElfW(Half) si = 0; si < ehdr.e_shnum; si++) {
                    if (shdrs[si].sh_type != SHT_SYMTAB) continue;
                    if (shdrs[si].sh_link >= ehdr.e_shnum) continue;
                    ElfW(Off) sym_off = shdrs[si].sh_offset;
                    ElfW(Xword) sym_sz = shdrs[si].sh_size;
                    ElfW(Off) str_off = shdrs[shdrs[si].sh_link].sh_offset;
                    ElfW(Xword) str_sz = shdrs[shdrs[si].sh_link].sh_size;
                    if (sym_sz == 0 || str_sz == 0) break;
                    uint32_t s_nsyms = (uint32_t)(sym_sz / sizeof(ElfW(Sym)));
                    std::vector<ElfW(Sym)> s_syms(s_nsyms);
                    std::vector<char> s_strtab(str_sz);
                    if (pread(fd, s_syms.data(), sym_sz, (off_t)sym_off) != (ssize_t)sym_sz ||
                        pread(fd, s_strtab.data(), str_sz, (off_t)str_off) != (ssize_t)str_sz) {
                        break;
                    }
                    for (uint32_t k = 1; k < s_nsyms; k++) {
                        const ElfW(Sym) & sym = s_syms[k];
                        if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
                        if (sym.st_name >= (uint32_t)str_sz) continue;
                        const char* sname = s_strtab.data() + sym.st_name;
                        if (strcmp(sname, c->want) == 0) {
                            HP_DBG("find_symbol: disk found '%s' in '%s'", c->want, path);
                            c->result = (void*)(info->dlpi_addr + sym.st_value);
                            close(fd);
                            return 1;
                        }
                    }
                    break; // only one SHT_SYMTAB per image
                }
                close(fd);
            }
            return 0;
        },
        &ctx);

    result = ctx.result;
    if (!result) goto not_found;
#endif

    // Cache and return the found address.
    if (slot) {
        slot->key_hash = cache_key;
        slot->result = result;
    }
    return result;

not_found:
    if (!quiet_not_found)
        HP_ERR("find_symbol: '%s' not found in images containing '%s'", sym_name, lib_substr);
    // Cache the miss so repeated lookups for an absent symbol are also fast.
    if (slot) {
        slot->key_hash = cache_key;
        slot->result = (void*)detail::kSymNotFoundVal;
    }
    return nullptr;
}

inline void* find_symbol_quiet(const char* lib_substr, const char* sym_name) {
    return find_symbol(lib_substr, sym_name, true);
}

// (find_symbols_batch removed — find_symbol() caches results after first call)

/*
 * demangle(sym)
 *
 * Demangle an Itanium-mangled C++ symbol (e.g. "__ZN25VM_G1CollectForAllocation4doitEv")
 * into a human-readable form (e.g. "VM_G1CollectForAllocation::doit()").
 * Returns the input unchanged if demangling fails (symbol is already readable).
 *
 * Useful for building description strings and for diagnostic output.
 * Thread-safe: uses a local allocation per call.
 */
inline std::string demangle(const char* sym) {
    if (!sym) return {};
    int status = 0;
    char* demangled = abi::__cxa_demangle(sym, nullptr, nullptr, &status);
    if (status == 0 && demangled) {
        std::string result(demangled);
        free(demangled);
        return result;
    }
    return std::string(sym);
}

#ifndef __APPLE__
namespace detail {
/*
 * static_symname_at(lib_substr, addr, out)
 *
 * On Linux ELF: finds the nearest function/object symbol (from the static
 * SHT_SYMTAB) whose address is ≤ addr, within the library whose path contains
 * lib_substr, and within the same mapping as addr.
 *
 * Returns true and writes the symbol name into `out` on success.
 * Returns false if the library or symbol table is not found.
 *
 * This is used by find_vtable_slot(SlotSpec) as a fallback when dladdr returns
 * no dli_sname (e.g. for LOCAL/HIDDEN vtable functions in libjvm.so on Linux).
 */
inline bool static_symname_at(const char* lib_substr, void* addr, std::string& out) {
    struct Ctx {
        const char* lib;
        uintptr_t target;
        uintptr_t best_addr;
        std::string name;
    };
    Ctx ctx{lib_substr, (uintptr_t)addr, 0, {}};
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            Ctx* c = (Ctx*)data;
            if (!info->dlpi_name || !strstr(info->dlpi_name, c->lib)) return 0;
            // Only consider the library that actually contains the target address.
            bool in_range = false;
            for (int i = 0; i < info->dlpi_phnum; i++) {
                if (info->dlpi_phdr[i].p_type != PT_LOAD) continue;
                uintptr_t seg_start = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
                uintptr_t seg_end = seg_start + info->dlpi_phdr[i].p_memsz;
                if (c->target >= seg_start && c->target < seg_end) {
                    in_range = true;
                    break;
                }
            }
            if (!in_range) return 0;
            const char* path = info->dlpi_name;
            int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) return 0;
            ElfW(Ehdr) ehdr;
            if (read(fd, &ehdr, sizeof(ehdr)) != (ssize_t)sizeof(ehdr) ||
                ehdr.e_ident[EI_MAG0] != ELFMAG0 || ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
                ehdr.e_shoff == 0 || ehdr.e_shnum == 0 || ehdr.e_shentsize != sizeof(ElfW(Shdr))) {
                close(fd);
                return 0;
            }
            std::vector<ElfW(Shdr)> shdrs(ehdr.e_shnum);
            if (pread(fd, shdrs.data(), ehdr.e_shnum * sizeof(ElfW(Shdr)), (off_t)ehdr.e_shoff) !=
                (ssize_t)(ehdr.e_shnum * sizeof(ElfW(Shdr)))) {
                close(fd);
                return 0;
            }
            for (ElfW(Half) si = 0; si < ehdr.e_shnum; si++) {
                if (shdrs[si].sh_type != SHT_SYMTAB) continue;
                if (shdrs[si].sh_link >= ehdr.e_shnum) continue;
                ElfW(Xword) sym_sz = shdrs[si].sh_size;
                ElfW(Xword) str_sz = shdrs[shdrs[si].sh_link].sh_size;
                if (sym_sz == 0 || str_sz == 0) break;
                uint32_t s_nsyms = (uint32_t)(sym_sz / sizeof(ElfW(Sym)));
                std::vector<ElfW(Sym)> s_syms(s_nsyms);
                std::vector<char> s_strtab(str_sz);
                if (pread(fd, s_syms.data(), sym_sz, (off_t)shdrs[si].sh_offset) !=
                        (ssize_t)sym_sz ||
                    pread(fd, s_strtab.data(), str_sz, (off_t)shdrs[shdrs[si].sh_link].sh_offset) !=
                        (ssize_t)str_sz) {
                    break;
                }
                for (uint32_t k = 1; k < s_nsyms; k++) {
                    const ElfW(Sym) & sym = s_syms[k];
                    if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
                    if (ELF64_ST_TYPE(sym.st_info) != STT_FUNC &&
                        ELF64_ST_TYPE(sym.st_info) != STT_GNU_IFUNC)
                        continue;
                    if (sym.st_name >= (uint32_t)str_sz) continue;
                    uintptr_t sym_addr = info->dlpi_addr + sym.st_value;
                    // Pick the symbol whose address is the closest ≤ target.
                    if (sym_addr <= c->target && sym_addr >= c->best_addr) {
                        // If the symbol has a known size, only pick it if target falls within it.
                        if (sym.st_size > 0 && c->target >= sym_addr + sym.st_size) continue;
                        c->best_addr = sym_addr;
                        c->name = s_strtab.data() + sym.st_name;
                    }
                }
                break;
            }
            close(fd);
            return 1; // stop at the first matching library
        },
        &ctx);
    if (!ctx.name.empty()) {
        out = std::move(ctx.name);
        return true;
    }
    return false;
}

/*
 * find_fn_by_demangled_disk(lib_substr, prefix, arg_types, out_addr)
 *
 * On Linux ELF: finds a function whose demangled name starts with `prefix`
 * (e.g. "MetaspaceGC::compute_new_size(") by scanning SHT_SYMTAB on disk.
 * This handles LOCAL/HIDDEN functions that are absent from DT_GNU_HASH.
 *
 * Returns true and writes the runtime address into `out_addr` on success.
 */
inline bool find_fn_by_demangled_disk(const char* lib_substr, const std::string& prefix,
                                      const char* arg_types, void*& out_addr) {
    struct Ctx {
        const char* lib;
        const std::string* prefix;
        const char* arg_types;
        void* result;
    };
    Ctx ctx{lib_substr, &prefix, arg_types, nullptr};
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            Ctx* c = (Ctx*)data;
            if (!info->dlpi_name || !strstr(info->dlpi_name, c->lib)) return 0;
            const char* path = info->dlpi_name;
            int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) return 0;
            ElfW(Ehdr) ehdr;
            if (read(fd, &ehdr, sizeof(ehdr)) != (ssize_t)sizeof(ehdr) ||
                ehdr.e_ident[EI_MAG0] != ELFMAG0 || ehdr.e_ident[EI_CLASS] != ELFCLASS64 ||
                ehdr.e_shoff == 0 || ehdr.e_shnum == 0 || ehdr.e_shentsize != sizeof(ElfW(Shdr))) {
                close(fd);
                return 0;
            }
            std::vector<ElfW(Shdr)> shdrs(ehdr.e_shnum);
            if (pread(fd, shdrs.data(), ehdr.e_shnum * sizeof(ElfW(Shdr)), (off_t)ehdr.e_shoff) !=
                (ssize_t)(ehdr.e_shnum * sizeof(ElfW(Shdr)))) {
                close(fd);
                return 0;
            }
            for (ElfW(Half) si = 0; si < ehdr.e_shnum; si++) {
                if (shdrs[si].sh_type != SHT_SYMTAB) continue;
                if (shdrs[si].sh_link >= ehdr.e_shnum) continue;
                ElfW(Xword) sym_sz = shdrs[si].sh_size;
                ElfW(Xword) str_sz = shdrs[shdrs[si].sh_link].sh_size;
                if (sym_sz == 0 || str_sz == 0) break;
                uint32_t s_nsyms = (uint32_t)(sym_sz / sizeof(ElfW(Sym)));
                std::vector<ElfW(Sym)> s_syms(s_nsyms);
                std::vector<char> s_strtab(str_sz);
                if (pread(fd, s_syms.data(), sym_sz, (off_t)shdrs[si].sh_offset) !=
                        (ssize_t)sym_sz ||
                    pread(fd, s_strtab.data(), str_sz, (off_t)shdrs[shdrs[si].sh_link].sh_offset) !=
                        (ssize_t)str_sz) {
                    break;
                }
                for (uint32_t k = 1; k < s_nsyms; k++) {
                    const ElfW(Sym) & sym = s_syms[k];
                    if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
                    if (ELF64_ST_TYPE(sym.st_info) != STT_FUNC &&
                        ELF64_ST_TYPE(sym.st_info) != STT_GNU_IFUNC)
                        continue;
                    if (sym.st_name >= (uint32_t)str_sz) continue;
                    const char* sname = s_strtab.data() + sym.st_name;
                    std::string dm = demangle(sname);
                    if (dm.find(*c->prefix) == 0) {
                        if (c->arg_types && c->arg_types[0] != '\0') {
                            if (dm.find(c->arg_types, c->prefix->size() - 1) == std::string::npos)
                                continue;
                        }
                        c->result = (void*)(info->dlpi_addr + sym.st_value);
                        close(fd);
                        return 1;
                    }
                }
                break;
            }
            close(fd);
            return 0; // keep searching other matching libraries
        },
        &ctx);
    if (ctx.result) {
        out_addr = ctx.result;
        return true;
    }
    return false;
}
} // namespace detail
#endif // !__APPLE__

/*
 * find_symbol_size(lib_substr, sym_name)
 *
 * Returns the byte size of the named symbol in the first matching loaded image,
 * or 0 if not found or size is unavailable.
 * On macOS: walks LC_SYMTAB nlist_64 entries; size = next symbol's address - this one's.
 * On Linux: reads st_size from the ELF dynamic symbol table.
 */
inline size_t find_symbol_size(const char* lib_substr, const char* sym_name) {
    if (!lib_substr || !sym_name) return 0;
    const char* want = sym_name + (sym_name[0] == '_' ? 1 : 0);

#ifdef __APPLE__
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char* name = _dyld_get_image_name(i);
        if (!name || !strstr(name, lib_substr)) continue;

        intptr_t slide = _dyld_get_image_vmaddr_slide(i);
        const mach_header_64* mh = (const mach_header_64*)_dyld_get_image_header(i);
        if (!mh || mh->magic != MH_MAGIC_64) continue;

        const load_command* lc = (const load_command*)((char*)mh + sizeof(mach_header_64));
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
            lc = (const load_command*)((char*)lc + lc->cmdsize);
        }
        if (!symtab || !linkedit || symtab->nsyms == 0) continue;

        const char* link_base = (const char*)((uintptr_t)linkedit->vmaddr + (uintptr_t)slide -
                                              (uintptr_t)linkedit->fileoff);
        const nlist_64* syms_ptr = (const nlist_64*)(link_base + symtab->symoff);
        const char* strtab = link_base + symtab->stroff;
        uintptr_t le_start = (uintptr_t)linkedit->vmaddr + (uintptr_t)slide;
        uintptr_t le_end = le_start + linkedit->vmsize;
        if ((uintptr_t)syms_ptr < le_start || (uintptr_t)syms_ptr >= le_end) continue;
        uint32_t strtab_size = (uint32_t)(le_end - (uintptr_t)strtab);

        // Find our symbol; also track the nearest following symbol in the same section.
        uintptr_t target_addr = 0;
        uint8_t target_sect = 0;
        uintptr_t next_addr = UINTPTR_MAX;

        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const nlist_64& s = syms_ptr[k];
            if ((s.n_type & 0xe0) != 0) continue;
            if (s.n_sect == NO_SECT) continue;
            if (s.n_un.n_strx >= strtab_size) continue;
            const char* sname = strtab + s.n_un.n_strx;
            if (sname[0] == '_') sname++;
            uintptr_t addr = (uintptr_t)s.n_value + (uintptr_t)slide;
            if (strcmp(sname, want) == 0) {
                target_addr = addr;
                target_sect = s.n_sect;
            }
        }
        if (!target_addr) continue;

        // Second pass: find smallest addr > target_addr in the same section.
        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const nlist_64& s = syms_ptr[k];
            if ((s.n_type & 0xe0) != 0) continue;
            if (s.n_sect == NO_SECT || s.n_sect != target_sect) continue;
            uintptr_t addr = (uintptr_t)s.n_value + (uintptr_t)slide;
            if (addr > target_addr && addr < next_addr) next_addr = addr;
        }
        if (next_addr == UINTPTR_MAX) return 0;
        return (size_t)(next_addr - target_addr);
    }
    return 0;
#else
    struct Ctx {
        const char* lib;
        const char* want;
        size_t size;
    };
    Ctx ctx{lib_substr, want, 0};
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            Ctx* c = (Ctx*)data;
            if (!info->dlpi_name || !strstr(info->dlpi_name, c->lib)) return 0;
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
            ElfW(Xword) strsz = 0;
            uint32_t* gnu_hash = nullptr;
            for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
                switch (d->d_tag) {
                case DT_SYMTAB:
                    symtab = (const ElfW(Sym)*)d->d_un.d_ptr;
                    break;
                case DT_STRTAB:
                    strtab = (const char*)d->d_un.d_ptr;
                    break;
                case DT_STRSZ:
                    strsz = d->d_un.d_val;
                    break;
                case DT_GNU_HASH:
                    gnu_hash = (uint32_t*)d->d_un.d_ptr;
                    break;
                default:
                    break;
                }
            }
            if (!symtab || !strtab || !gnu_hash) return 0;
            // Use gnu_hash bloom/bucket chain to find symbol count.
            uint32_t nbuckets = gnu_hash[0];
            uint32_t symoffset = gnu_hash[1];
            uint32_t bloom_size = gnu_hash[2];
            const uint32_t* buckets =
                gnu_hash + 4 + (bloom_size * sizeof(ElfW(Addr)) / sizeof(uint32_t));
            const uint32_t* chains = buckets + nbuckets;
            // Find max symbol index to bound scan.
            uint32_t max_sym = symoffset;
            for (uint32_t b = 0; b < nbuckets; b++)
                if (buckets[b] > max_sym) max_sym = buckets[b];
            for (uint32_t s = symoffset; s <= max_sym + 128; s++) {
                const ElfW(Sym) & sym = symtab[s];
                if (strsz > 0 && sym.st_name >= (uint32_t)strsz) break;
                const char* sname = strtab + sym.st_name;
                if (strcmp(sname, c->want) == 0) {
                    c->size = (size_t)sym.st_size;
                    return 1;
                }
                if (s >= symoffset && (chains[s - symoffset] & 1)) break; // end of chain
            }
            return 0;
        },
        &ctx);
    return ctx.size;
#endif
}

/*
 * find_local_symbol(lib_substr, sym_name, size_out)
 *
 * Like find_symbol(), but also finds *local* (non-exported) symbols and reports
 * the symbol's size (0 if unknown).  Same exactly-one-leading-underscore
 * stripping as find_symbol().
 * Linux: reads the on-disk .symtab of the matching image (then .dynsym) and adds
 *   the load bias.  A stripped libjvm has no .symtab, so only exported symbols
 *   resolve there.  Every file offset is validated against the mapped file size.
 * macOS: delegates to find_symbol() (its __LINKEDIT scan includes local
 *   symbols); size_out is set to 0.
 */
#ifdef __APPLE__
inline void* find_local_symbol(const char* lib_substr, const char* sym_name,
                               size_t* size_out = nullptr) {
    if (size_out) *size_out = 0;
    return find_symbol(lib_substr, sym_name);
}
#else
namespace detail {
inline bool elf_range_ok(size_t file_size, uint64_t off, uint64_t len) {
    return off <= file_size && len <= file_size - off;
}

inline void* elf_symtab_find(const char* path, uintptr_t bias, const char* want, size_t* size_out) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return nullptr;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(ElfW(Ehdr))) {
        close(fd);
        return nullptr;
    }
    const size_t fsize = (size_t)st.st_size;
    void* map = mmap(nullptr, fsize, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return nullptr;
    const uint8_t* base = (const uint8_t*)map;
    const ElfW(Ehdr)* eh = (const ElfW(Ehdr)*)base;
    void* result = nullptr;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) == 0 && eh->e_shoff &&
        eh->e_shentsize == sizeof(ElfW(Shdr)) &&
        elf_range_ok(fsize, eh->e_shoff, (uint64_t)eh->e_shnum * sizeof(ElfW(Shdr)))) {
        const ElfW(Shdr)* sh = (const ElfW(Shdr)*)(base + eh->e_shoff);
        for (int pass = 0; pass < 2 && !result; pass++) { // .symtab, then .dynsym
            uint32_t want_type = (pass == 0) ? SHT_SYMTAB : SHT_DYNSYM;
            for (int i = 0; i < eh->e_shnum && !result; i++) {
                if (sh[i].sh_type != want_type || sh[i].sh_entsize != sizeof(ElfW(Sym))) continue;
                if (sh[i].sh_link >= eh->e_shnum) continue;
                const ElfW(Shdr) & str = sh[sh[i].sh_link];
                if (!elf_range_ok(fsize, sh[i].sh_offset, sh[i].sh_size)) continue;
                if (!elf_range_ok(fsize, str.sh_offset, str.sh_size)) continue;
                const ElfW(Sym)* syms = (const ElfW(Sym)*)(base + sh[i].sh_offset);
                const char* strs = (const char*)(base + str.sh_offset);
                size_t count = sh[i].sh_size / sh[i].sh_entsize;
                for (size_t k = 0; k < count; k++) {
                    if (syms[k].st_shndx == SHN_UNDEF || syms[k].st_value == 0) continue;
                    if (syms[k].st_name >= str.sh_size) continue;
                    size_t room = (size_t)str.sh_size - syms[k].st_name;
                    if (!memchr(strs + syms[k].st_name, 0, room)) continue; // unterminated
                    if (strcmp(strs + syms[k].st_name, want) == 0) {
                        result = (void*)(bias + (uintptr_t)syms[k].st_value);
                        if (size_out) *size_out = (size_t)syms[k].st_size;
                        break;
                    }
                }
            }
        }
    }
    munmap(map, fsize);
    return result;
}
} // namespace detail

inline void* find_local_symbol(const char* lib_substr, const char* sym_name,
                               size_t* size_out = nullptr) {
    if (size_out) *size_out = 0;
    if (!lib_substr || !sym_name) {
        HP_ERR("find_local_symbol: null argument");
        return nullptr;
    }
    struct Req {
        const char* lib;
        const char* want;
        size_t* size_out;
        void* result;
    };
    Req r{lib_substr, sym_name + (sym_name[0] == '_' ? 1 : 0), size_out, nullptr};
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            Req* q = (Req*)data;
            const char* name = info->dlpi_name;
            char self[4096];
            if (!name || !name[0]) { // main executable
                ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
                if (n <= 0) return 0;
                self[n] = '\0';
                name = self;
            }
            if (!strstr(name, q->lib)) return 0;
            void* a =
                detail::elf_symtab_find(name, (uintptr_t)info->dlpi_addr, q->want, q->size_out);
            if (a) {
                q->result = a;
                return 1;
            }
            return 0;
        },
        &r);
    if (!r.result && !g_find_symbol_quiet)
        HP_ERR("find_local_symbol: '%s' not found in images containing '%s'", sym_name, lib_substr);
    return r.result;
}
#endif

// ─────────────────────────────────────────────────────────────────────────────
// Executable pages (W^X): allocate RW, fill, then exec_page_seal() to RX.
// Verified on Linux x86_64; macOS arm64 would additionally need MAP_JIT (see
// jit_memory.h).
// ─────────────────────────────────────────────────────────────────────────────

inline void* exec_page_alloc(size_t len) {
    void* p = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

// Flip a filled page to RX and flush the instruction cache.  False if the kernel refuses.
inline bool exec_page_seal(void* page, size_t len) {
    if (mprotect(page, len, PROT_READ | PROT_EXEC) != 0) return false;
    __builtin___clear_cache((char*)page, (char*)page + len);
    return true;
}

inline void exec_page_free(void* page, size_t len) {
    if (page) munmap(page, len);
}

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
    if (!addr) {
        HP_ERR("make_writable: null addr");
        return false;
    }
#ifdef __APPLE__
    mach_port_t task = mach_task_self();
    vm_address_t page = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr =
        vm_protect(task, page, page_len, false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;
    kr = vm_protect(task, page, page_len, false, VM_PROT_READ | VM_PROT_WRITE);
    if (kr == KERN_SUCCESS) return true;
    HP_ERR("make_writable: vm_protect failed at %p len=%zu (kr=%d)", addr, len, (int)kr);
    return false;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t plen = len + ((uintptr_t)addr - page);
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
    if (!addr) {
        HP_ERR("make_text_writable: null addr");
        return false;
    }
#ifdef __APPLE__
    mach_port_t task = mach_task_self();
    vm_address_t page = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr =
        vm_protect(task, page, page_len, false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;
    HP_ERR("make_text_writable: vm_protect(RWX) failed at %p len=%zu (kr=%d)", addr, len, (int)kr);
    return false;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t plen = len + ((uintptr_t)addr - page);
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
    if (!addr) {
        HP_ERR("restore_protection: null addr");
        return false;
    }
#ifdef __APPLE__
    mach_port_t task = mach_task_self();
    vm_address_t page = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr = vm_protect(task, page, page_len, false, prot);
    if (kr != KERN_SUCCESS)
        HP_ERR("restore_protection: vm_protect failed at %p (kr=%d)", addr, (int)kr);
    return kr == KERN_SUCCESS;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t plen = len + ((uintptr_t)addr - page);
    if (mprotect((void*)page, plen, prot) == 0) return true;
    HP_ERR("restore_protection: mprotect failed at %p (errno=%d)", addr, (int)errno);
    return false;
#endif
}

inline bool query_page_protection(const void* addr,
#ifdef __APPLE__
                                  vm_prot_t* prot_out
#else
                                  int* prot_out
#endif
) {
    if (!addr || !prot_out) {
        HP_ERR("query_page_protection: null argument (addr=%p prot_out=%p)", addr, (void*)prot_out);
        return false;
    }
#ifdef __APPLE__
    vm_address_t region = (vm_address_t)addr;
    vm_size_t size = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = vm_region_64(mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &cnt, &obj);
    if (kr != KERN_SUCCESS || region > (vm_address_t)addr) {
        HP_ERR("query_page_protection: vm_region_64 failed for %p (kr=%d)", addr, (int)kr);
        return false;
    }
    *prot_out = info.protection;
    return true;
#else
    uintptr_t target = (uintptr_t)addr;
    FILE* maps = fopen("/proc/self/maps", "r");
    if (!maps) {
        HP_ERR("query_page_protection: fopen(/proc/self/maps) failed (errno=%d)", (int)errno);
        return false;
    }

    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), maps)) {
        unsigned long long start = 0;
        unsigned long long end = 0;
        char perms[5] = {};
        if (sscanf(line, "%llx-%llx %4s", &start, &end, perms) != 3) continue;
        if (target < (uintptr_t)start || target >= (uintptr_t)end) continue;

        int prot = 0;
        if (perms[0] == 'r') prot |= PROT_READ;
        if (perms[1] == 'w') prot |= PROT_WRITE;
        if (perms[2] == 'x') prot |= PROT_EXEC;
        *prot_out = prot;
        found = true;
        break;
    }
    fclose(maps);
    if (!found) {
        HP_ERR("query_page_protection: address %p not found in /proc/self/maps", addr);
    }
    return found;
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
    reinterpret_cast<std::atomic<void*>*>(location)->store(new_value, std::memory_order_seq_cst);
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

// ─────────────────────────────────────────────────────────────────────────────
// Internal helpers
// ─────────────────────────────────────────────────────────────────────────────

namespace detail {

inline void atomic_store_ptr(void*** loc, void** value) {
    reinterpret_cast<std::atomic<void*>*>(loc)->store(value, std::memory_order_seq_cst);
}

// For writing a function pointer into a vtable slot
inline void atomic_store_ptr(void** loc, void* value) {
    reinterpret_cast<std::atomic<void*>*>(loc)->store(value, std::memory_order_seq_cst);
}

// Itanium ABI: [offset-to-top][RTTI ptr][vfunc0][vfunc1]...
//                ^vtable_sym              ^vptr
inline void** vptr_base_of(void* vtable_sym_addr) {
    return (void**)((char*)vtable_sym_addr + 2 * sizeof(void*));
}

// ── Patch base class ──────────────────────────────────────────────────────────

struct PatchBase {
    virtual bool is_active_base() const = 0;
    virtual void revert_base() = 0;
    virtual ~PatchBase() = default;
};

// ── Process-global patch registry ────────────────────────────────────────────

enum class PatchType { Vtable, Inline, Instance };

struct PatchRecord {
    PatchType type;
    bool active;
    const char* sym;
    void* slot_ptr; // key for deactivation (vtable: address of slot; others: fn address)
    void* orig_addr;
    void* repl_addr;
};

static constexpr int kMaxRegistry = 65;

struct PatchRegistry {
    PatchRecord entries[kMaxRegistry] = {};
    int count = 0;
    std::mutex lock;
    PatchRegistry() = default;
    ~PatchRegistry() = default;
};

// Intentional leak: allocated once and never freed, so g_registry() is always
// valid even when called from static destructors during CRT teardown.
// This avoids "mutex lock failed: Invalid argument" crashes that occur when
// file-scope AgentContext / InstanceVtablePatch statics are destroyed after
// a function-local static would normally have been torn down.
inline PatchRegistry& g_registry() {
    static PatchRegistry* r = new PatchRegistry();
    return *r;
}

inline void registry_add(PatchType t, const char* sym, void* slot_ptr, void* orig, void* repl) {
    PatchRegistry& r = g_registry();
    std::lock_guard<std::mutex> guard(r.lock);
    for (int i = 0; i < r.count; i++) {
        if (r.entries[i].slot_ptr == slot_ptr) {
            r.entries[i] = {t, true, sym, slot_ptr, orig, repl};
            return;
        }
    }
    for (int i = 0; i < r.count; i++) {
        if (!r.entries[i].active) {
            r.entries[i] = {t, true, sym, slot_ptr, orig, repl};
            return;
        }
    }
    if (r.count < kMaxRegistry) {
        r.entries[r.count++] = {t, true, sym, slot_ptr, orig, repl};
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
        if (r.entries[i].slot_ptr == slot_ptr && !r.entries[i].active) {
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
    const char* lib;        ///< Library path substring, e.g. "libjvm"
    const char* vtable_sym; ///< Mangled vtable symbol, e.g. "__ZTV25VM_G1CollectForAllocation"
    const char* method_sym; ///< Mangled method symbol, e.g. "_ZN25VM_G1CollectForAllocation4doitEv"
    const char*
        description; ///< Human-readable name for logs, e.g. "VM_G1CollectForAllocation::doit()"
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
inline int scan_vtable_base(void** base, void* method_addr, int max_scan, const char* description) {
    if (!base || !method_addr || max_scan <= 0) return -1;
    if (!detail::is_readable(base)) {
        HP_ERR("scan_vtable_base: %s — base %p is not readable", description ? description : "?",
               (void*)base);
        return -1;
    }

    HP_DBG("scan_vtable_base: %s scanning 0..%d", description, max_scan - 1);

    for (int i = 0; i < max_scan; i++) {
        if (!base[i]) continue; // null slot — vtable padding or unresolved thunk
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

/*
 * VtableSlotCandidates<N> — try N alternative (vtable_sym, method_sym) pairs in order.
 *
 * JDK versions differ in class names, method signatures, and mangling.  Rather than
 * writing one VtableSlot per JDK version and selecting at compile time, list all
 * candidates and let find_vtable_slot() try each at runtime.
 *
 * Example — handle JDK 21 and JDK 25 method rename:
 *
 *   static const hp::VtableSlotCandidates<2> MY_SLOT = { "libjvm",
 *       "VM_G1Collect::doit()", {
 *         { "__ZTV25VM_G1CollectForAllocation", "__ZN25VM_G1CollectForAllocation4doitEv" },
 *         { "__ZTV21VM_G1CollectForAlloc",      "__ZN21VM_G1CollectForAlloc4doitEv" },
 *       }
 *   };
 *   int slot = hp::find_vtable_slot(MY_SLOT);
 *
 * On Linux the platform prefix is "_ZTV"/"_ZN"; on macOS it is "__ZTV"/"__ZN".
 * List the macOS forms — find_symbol() strips one leading underscore automatically.
 */
template <int N> struct VtableSlotCandidates {
    static_assert(N >= 1 && N <= 32, "VtableSlotCandidates: N must be 1..32");
    struct Pair {
        const char* vtable_sym; ///< Mangled vtable symbol, e.g. "__ZTV25VM_G1CollectForAllocation"
        const char*
            method_sym; ///< Mangled method symbol, e.g. "__ZN25VM_G1CollectForAllocation4doitEv"
    };
    const char* lib;         ///< Library path substring, e.g. "libjvm"
    const char* description; ///< Human-readable name for logs
    Pair candidates[N];
};

/*
 * find_vtable_slot(VtableSlotCandidates) — try each candidate in order, return first match.
 *
 * Logs which candidate matched (or that all failed).
 * Returns slot index (≥0) or -1 if no candidate matched.
 */
template <int N> inline int find_vtable_slot(const VtableSlotCandidates<N>& c, int max_scan = 512) {
    for (int i = 0; i < N; i++) {
        const VtableSlot s{c.lib, c.candidates[i].vtable_sym, c.candidates[i].method_sym,
                           c.description};
        void* vtable = find_symbol(s.lib, s.vtable_sym);
        if (!vtable) continue;
        void* method = find_symbol(s.lib, s.method_sym);
        if (!method) continue;
        void** base = (void**)vtable + 2;
        int slot = scan_vtable_base(base, method, max_scan, s.description);
        if (slot >= 0) {
            HP_INFO("find_vtable_slot: %s found at slot %d (candidate %d/%d: %s)", c.description,
                    slot, i + 1, N, s.vtable_sym);
            return slot;
        }
    }
    HP_ERR("find_vtable_slot: %s — none of %d candidate(s) matched", c.description, N);
    return -1;
}

// ─────────────────────────────────────────────────────────────────────────────
// SlotSpec — human-readable vtable slot descriptor (no mangling required)
// ─────────────────────────────────────────────────────────────────────────────

/*
 * SlotSpec — describes a vtable slot by unmangled class/method names.
 *
 * Resolved at runtime by building the mangled vtable symbol from class_name,
 * then walking vtable slots and demangling each pointer to find the match.
 *
 * Use the HP_SLOT / HP_SLOT_ARGS / HP_SLOT_IN macros to construct these.
 */
struct SlotSpec {
    const char* lib;         ///< Library path substring, e.g. "libjvm"
    const char* class_name;  ///< Unmangled class name, e.g. "VM_G1CollectForAllocation"
    const char* method_name; ///< Unmangled method name, e.g. "doit"
    const char* arg_types;   ///< Optional arg types for disambiguation,
                             ///< e.g. "GCCause::Cause" — nullptr = first match
    /// Optional: class whose implementation occupies the slot — for methods
    /// inherited (not overridden) from a base class, e.g. JfrDCmd::execute in
    /// a JfrStartFlightRecordingDCmd vtable. nullptr = use class_name.
    const char* method_class = nullptr;
};

/*
 * make_vtable_sym(class_name)
 *
 * Build the Itanium-mangled vtable symbol at runtime.
 * "__ZTV" + decimal_length + class_name
 * e.g. "VM_G1CollectForAllocation" (25 chars) → "__ZTV25VM_G1CollectForAllocation"
 *
 * find_symbol() strips one leading underscore automatically, so the
 * macOS double-underscore form works on Linux too.
 */
inline std::string make_vtable_sym(const char* class_name) {
    if (!class_name) return {};
    return std::string(syms::vtable_prefix) + std::to_string(strlen(class_name)) + class_name;
}

inline void* find_symbol(const char* lib_substr, VtableSymbol sym, bool quiet_not_found) {
    if (!sym.class_name) {
        if (!quiet_not_found) HP_ERR("find_symbol: null VtableSymbol class_name");
        return nullptr;
    }
    std::string vtable_sym = make_vtable_sym(sym.class_name);
    return find_symbol(lib_substr, vtable_sym.c_str(), quiet_not_found);
}

// Forward declaration for the ASan query API — needed at file scope, not inside a function.
// GCC defines __SANITIZE_ADDRESS__; clang uses __has_feature(address_sanitizer).
// We cannot write both in a single #if because GCC does not define __has_feature
// as a macro and will error on __has_feature(...) in a preprocessor expression.
#ifdef __has_feature
#if __has_feature(address_sanitizer)
#define HP_ASAN_ACTIVE_ 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(HP_ASAN_ACTIVE_)
#define HP_ASAN_ACTIVE_ 1
#endif
#ifdef HP_ASAN_ACTIVE_
extern "C" int __asan_address_is_poisoned(const void*);
#endif

/*
 * vtable_nslots(lib, vtable_sym, max_scan)
 *
 * Estimate the number of virtual function slots in a vtable by scanning for
 * consecutive non-null pointers beyond the ABI header (offset-to-top + RTTI).
 *
 * Useful for determining the `nslots` argument to InstanceVtablePatch::prepare().
 * The returned count is the number of slots that appear populated, capped at max_scan.
 *
 * Example:
 *   int n = hp::vtable_nslots("libjvm", "__ZTV15G1CollectedHeap");
 *   g_patch.prepare(heap_obj, n + 4);  // +4 headroom for derived overrides
 */
inline int vtable_nslots(const char* lib, const char* vtable_sym, int max_scan = 512) {
    void* vtable = find_symbol(lib, vtable_sym);
    if (!vtable) {
        HP_ERR("vtable_nslots: '%s' not found", vtable_sym);
        return -1;
    }
    void** base = (void**)vtable + 2; // skip offset-to-top and RTTI
    if (!detail::is_readable(base)) {
        HP_ERR("vtable_nslots: vptr base %p not readable", (void*)base);
        return -1;
    }
    int n = 0;
    // Clamp max_scan to the symbol's actual byte size when available.
    // On some builds (e.g. ASan with instrumented globals) the symbol table
    // may report a larger size than the true vtable; dladdr per slot stops early.
    size_t sym_size = find_symbol_size(lib, vtable_sym);
    if (sym_size > 0) {
        int size_slots = (int)(sym_size / sizeof(void*)) - 2; // subtract offset-to-top + RTTI
        if (size_slots > 0 && size_slots < max_scan) max_scan = size_slots;
    }
    for (int i = 0; i < max_scan; i++) {
        if (!detail::is_readable(base + i)) break;
#ifdef HP_ASAN_ACTIVE_
        // Under ASan, reads past a symbol's true end are poisoned even if page-readable.
        // Use the ASan query API to avoid false-positive overflow reports.
        if (__asan_address_is_poisoned(base + i)) break;
#endif
        void* fn = base[i];
        if (!fn) break; // null slot marks end of vtable
        // Verify this looks like a code pointer via dladdr — stops at the first
        // slot that doesn't resolve to a known function (e.g. past-the-end padding).
        // On Linux ELF, vtable function pointers are often LOCAL/non-exported, so
        // dli_sname may be null even for valid slots; use dli_fname (library path)
        // as the liveness check instead.
        Dl_info info{};
#ifdef __APPLE__
        if (!dladdr(fn, &info) || !info.dli_sname) break;
#else
        if (!dladdr(fn, &info) || !info.dli_fname) break;
#endif
        n = i + 1;
    }
    HP_DBG("vtable_nslots: %s → %d slots", vtable_sym, n);
    return n;
}

/*
 * find_vtable_slot(SlotSpec, max_scan)
 *
 * Locate a vtable slot by demangled name matching — no mangled symbols needed.
 * Builds the vtable symbol from spec.class_name, walks slots [0, max_scan),
 * demangles each pointer, and matches "ClassName::method_name(" + optional arg_types.
 *
 * Returns slot index (≥0) or -1 on failure.
 */
inline int find_vtable_slot(const SlotSpec& s, int max_scan = 512) {
    if (!s.lib || !s.class_name || !s.method_name) {
        HP_ERR("find_vtable_slot(SlotSpec): null field");
        return -1;
    }
    std::string vtable_sym = make_vtable_sym(s.class_name);
    void* vtable = find_symbol(s.lib, vtable_sym.c_str());
    if (!vtable) {
        HP_ERR("find_vtable_slot: vtable '%s' not found in '%s'", vtable_sym.c_str(), s.lib);
        return -1;
    }
    void** base = (void**)vtable + 2;
    if (!detail::is_readable(base)) {
        HP_ERR("find_vtable_slot: vtable base %p not readable", (void*)base);
        return -1;
    }
    const char* mclass = (s.method_class && s.method_class[0]) ? s.method_class : s.class_name;
    std::string prefix = std::string(mclass) + "::" + s.method_name + "(";
    for (int i = 0; i < max_scan; i++) {
        if (!detail::is_readable(base + i)) break;
        if (!base[i]) break;
        // Use dladdr to get the mangled symbol name for the function at this slot.
        // On Linux ELF, vtable functions are often LOCAL/non-exported, so dladdr
        // may not return dli_sname; fall back to a disk-based static symtab scan.
        Dl_info info{};
        const char* sname_ptr = nullptr;
        std::string sname_buf; // used if dladdr fallback needed
        if (dladdr(base[i], &info) && info.dli_sname) {
            sname_ptr = info.dli_sname;
        }
#ifndef __APPLE__
        else if (detail::static_symname_at(s.lib, base[i], sname_buf)) {
            sname_ptr = sname_buf.c_str();
        }
#endif
        if (!sname_ptr) continue;
        std::string dm = demangle(sname_ptr);
        if (dm.find("::") == std::string::npos) continue;
        auto pos = dm.find(prefix);
        if (pos == std::string::npos) continue;
        if (s.arg_types && s.arg_types[0] != '\0') {
            if (dm.find(s.arg_types, pos + prefix.size() - 1) == std::string::npos) continue;
        }
        HP_INFO("find_vtable_slot: %s::%s (vtable of %s) found at slot %d (%s)", mclass,
                s.method_name, s.class_name, i, dm.c_str());
        return i;
    }
    HP_ERR("find_vtable_slot: %s::%s%s%s%s (vtable of %s) not found in '%s' (0..%d)", mclass,
           s.method_name, s.arg_types ? "(" : "", s.arg_types ? s.arg_types : "",
           s.arg_types ? ")" : "", s.class_name, s.lib, max_scan - 1);
    return -1;
}

// ─────────────────────────────────────────────────────────────────────────────

/*
 * FnSpec — human-readable descriptor for a non-virtual (free or member) function.
 *
 * Analogous to SlotSpec but for inline (non-virtual) functions. No mangled
 * symbol name required — find_fn_by_demangled() locates the function at runtime
 * by scanning the loaded image and matching the demangled prefix
 * "class_name::method_name(".
 *
 * Use the HP_FN / HP_FN_IN macros to construct these.
 */
struct FnSpec {
    const char* lib;         // e.g. "libjvm"
    const char* class_name;  // unmangled class name, e.g. "JfrChunkWriter"
    const char* method_name; // unmangled method name, e.g. "close"
    // Optional argument anchor for overload verification. Searched as a
    // substring of the demangled signature at/after the '(' of the parameter
    // list, e.g. "char const*, int, bool" or "VM_Operation*". Use the full
    // parameter list verified against the platform demangler whenever the
    // method is overloaded — see HP_FN_ARGS. nullptr = first match.
    const char* arg_types = nullptr;
};

/*
 * find_fn_by_demangled(FnSpec)
 *
 * Locate a non-virtual function by demangled name — no mangled symbol needed.
 * Iterates all exported symbols in the named library and returns the address of
 * the first one whose demangled name starts with "class_name::method_name(";
 * when s.arg_types is set it must additionally appear at/after the '(' of the
 * parameter list (same semantics as find_vtable_slot).
 *
 * Returns the function address, or nullptr if not found.
 *
 * This is O(N) over the exported symbol table of the library and runs once at
 * agent startup — acceptable cost.
 */
inline void* find_fn_by_demangled(const FnSpec& s) {
    if (!s.lib || !s.class_name || !s.method_name) {
        HP_ERR("find_fn_by_demangled: null field");
        return nullptr;
    }
    std::string prefix = std::string(s.class_name) + "::" + s.method_name + "(";

#ifdef __APPLE__
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char* img_name = _dyld_get_image_name(i);
        if (!img_name || !strstr(img_name, s.lib)) continue;

        const mach_header_64* mh = (const mach_header_64*)_dyld_get_image_header(i);
        intptr_t slide = _dyld_get_image_vmaddr_slide(i);
        if (!mh || mh->magic != MH_MAGIC_64) continue;

        const load_command* lc = (const load_command*)((char*)mh + sizeof(mach_header_64));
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
            lc = (const load_command*)((char*)lc + lc->cmdsize);
        }
        if (!symtab || !linkedit || symtab->nsyms == 0) continue;

        const char* link_base = (const char*)((uintptr_t)linkedit->vmaddr + (uintptr_t)slide -
                                              (uintptr_t)linkedit->fileoff);
        const nlist_64* syms_ptr = (const nlist_64*)(link_base + symtab->symoff);
        const char* strtab = link_base + symtab->stroff;

        for (uint32_t j = 0; j < symtab->nsyms; j++) {
            const nlist_64& nl = syms_ptr[j];
            if ((nl.n_type & N_TYPE) != N_SECT) continue;
            if (nl.n_value == 0) continue;
            const char* raw = strtab + nl.n_un.n_strx;
            // Strip leading underscore (Mach-O convention)
            const char* sname = (raw[0] == '_') ? raw + 1 : raw;
            std::string dm = demangle(sname);
            if (dm.find(prefix) == 0) {
                if (s.arg_types && s.arg_types[0] != '\0') {
                    if (dm.find(s.arg_types, prefix.size() - 1) == std::string::npos) continue;
                }
                void* addr = (void*)((uintptr_t)nl.n_value + (uintptr_t)slide);
                HP_INFO("find_fn_by_demangled: %s::%s found @ %p (%s)", s.class_name, s.method_name,
                        addr, dm.c_str());
                return addr;
            }
        }
        break; // found the right image but method not there
    }
#else // Linux: dl_iterate_phdr + DT_GNU_HASH / DT_SYMTAB
    struct Ctx {
        const char* lib_substr;
        std::string prefix;
        const char* arg_types;
        void* result;
    };
    Ctx ctx{s.lib, prefix, s.arg_types, nullptr};

    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* data) -> int {
            Ctx* c = (Ctx*)data;
            if (!info->dlpi_name || !strstr(info->dlpi_name, c->lib_substr)) return 0;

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
            ElfW(Xword) strsz = 0;
            for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
                switch (d->d_tag) {
                case DT_SYMTAB:
                    symtab = (const ElfW(Sym)*)d->d_un.d_ptr;
                    break;
                case DT_STRTAB:
                    strtab = (const char*)d->d_un.d_ptr;
                    break;
                case DT_STRSZ:
                    strsz = d->d_un.d_val;
                    break;
                case DT_GNU_HASH:
                    gnu_hash = (const uint32_t*)d->d_un.d_ptr;
                    break;
                default:
                    break;
                }
            }
            if (!symtab || !strtab || !gnu_hash) return 0;

            uint32_t nbuckets = gnu_hash[0];
            uint32_t symoffset = gnu_hash[1];
            uint32_t bloom_size = gnu_hash[2];
            const uint32_t* buckets = gnu_hash + 4 + bloom_size * (sizeof(ElfW(Addr)) / 4);
            const uint32_t* chains = buckets + nbuckets;

            static constexpr uint32_t kMaxSyms = 1u << 20;
            uint32_t max_idx = symoffset;
            for (uint32_t b = 0; b < nbuckets; b++) {
                uint32_t idx = buckets[b];
                if (idx == 0 || idx < symoffset) continue;
                while (idx < kMaxSyms) {
                    uint32_t h = chains[idx - symoffset];
                    if (idx > max_idx) max_idx = idx;
                    if (h & 1) break;
                    idx++;
                }
            }
            uint32_t nsyms = max_idx + 1;

            for (uint32_t idx = symoffset; idx < nsyms; idx++) {
                const ElfW(Sym) & sym = symtab[idx];
                if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
                if (strsz > 0 && sym.st_name >= (uint32_t)strsz) continue;
                std::string dm = demangle(strtab + sym.st_name);
                if (dm.find(c->prefix) == 0) {
                    if (c->arg_types && c->arg_types[0] != '\0') {
                        if (dm.find(c->arg_types, c->prefix.size() - 1) == std::string::npos)
                            continue;
                    }
                    c->result = (void*)(info->dlpi_addr + sym.st_value);
                    return 1;
                }
            }
            return 0;
        },
        &ctx);

    if (ctx.result) {
        HP_INFO("find_fn_by_demangled: %s::%s found @ %p", s.class_name, s.method_name, ctx.result);
        return ctx.result;
    }
    // DT_GNU_HASH only contains exported (dynamic) symbols; LOCAL/HIDDEN
    // functions (e.g. MetaspaceGC::compute_new_size) are absent. Fall back to
    // a full SHT_SYMTAB scan on disk.
    void* disk_result = nullptr;
    if (detail::find_fn_by_demangled_disk(s.lib, prefix, s.arg_types, disk_result)) {
        HP_INFO("find_fn_by_demangled: %s::%s found @ %p (disk scan)", s.class_name, s.method_name,
                disk_result);
        return disk_result;
    }
#endif

    HP_ERR("find_fn_by_demangled: %s::%s not found in '%s'", s.class_name, s.method_name, s.lib);
    return nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────

/*
 * verify_slot(lib, vtable_sym, slot, expected_fn)
 *
 * Confirm that vtable slot N currently holds expected_fn.
 * Returns true if the slot matches, false (+ error message) otherwise.
 * Prefer VtableSlot + find_vtable_slot() for new code.
 */
inline bool verify_slot(const char* lib, const char* vtable_sym, int slot, void* expected_fn) {
    void* sym = find_symbol(lib, vtable_sym);
    if (!sym) return false;
    void** vptr_base = detail::vptr_base_of(sym);
    void* actual = vptr_base[slot];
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
template <typename Fn> struct VtablePatch : detail::PatchBase {
    static_assert(std::is_pointer<Fn>::value, "VtablePatch: Fn must be a function pointer type");

    Fn orig = nullptr;                // Original fn — non-null on success, callable from hook
    void** slot_ptr = nullptr;        // nullptr after revert()
    void** slot_ptr_saved_ = nullptr; // never cleared — used by apply()
    Fn repl_ = nullptr;
#ifdef __APPLE__
    vm_prot_t restore_prot_ = 0;
#else
    int restore_prot_ = 0;
#endif

    bool is_active() const { return slot_ptr != nullptr; }

    void revert_base() override { revert(); }
    bool is_active_base() const override { return is_active(); }

    void revert() {
        if (!slot_ptr || !orig) return;
        void** sp = slot_ptr; // save before clearing
        bool writable = make_writable(slot_ptr, sizeof(void*));
        if (!writable) {
            HP_ERR("VtablePatch::revert: make_writable failed for slot %p — patch remains active",
                   (void*)sp);
            return;
        }
        detail::atomic_store_ptr(slot_ptr, (void*)orig);
        bool restored = false;
#ifdef __APPLE__
        restored =
            restore_protection(slot_ptr, sizeof(void*),
                               restore_prot_ ? restore_prot_ : (VM_PROT_READ | VM_PROT_EXECUTE));
#else
        restored = restore_protection(slot_ptr, sizeof(void*),
                                      restore_prot_ ? restore_prot_ : (PROT_READ | PROT_EXEC));
#endif
        if (!restored) {
            HP_ERR("VtablePatch::revert: failed to restore protection for slot %p", (void*)sp);
        }
        slot_ptr = nullptr;
        detail::registry_deactivate_by_slot(sp);
        HP_INFO("VtablePatch: reverted");
    }

    bool apply() {
        if (is_active()) return true;
        if (!slot_ptr_saved_ || !repl_) return false;
        slot_ptr = slot_ptr_saved_;
        if (!make_writable(slot_ptr, sizeof(void*))) {
            slot_ptr = nullptr;
            return false;
        }
        detail::atomic_store_ptr(slot_ptr, (void*)repl_);
        bool restored = false;
#ifdef __APPLE__
        restored =
            restore_protection(slot_ptr, sizeof(void*),
                               restore_prot_ ? restore_prot_ : (VM_PROT_READ | VM_PROT_EXECUTE));
#else
        restored = restore_protection(slot_ptr, sizeof(void*),
                                      restore_prot_ ? restore_prot_ : (PROT_READ | PROT_EXEC));
#endif
        if (!restored) {
            HP_ERR("VtablePatch::apply: failed to restore protection for slot %p", (void*)slot_ptr);
            detail::atomic_store_ptr(slot_ptr, (void*)orig);
            slot_ptr = nullptr;
            return false;
        }
        detail::registry_reactivate_by_slot(slot_ptr);
        return true;
    }

    bool _init(const char* lib, const char* vtable_sym, const char* method_sym, Fn replacement) {
        VtableSlot s{lib, vtable_sym, method_sym, method_sym};
        int slot = find_vtable_slot(s);
        if (slot < 0) return false;
        return _apply_at_slot(lib, vtable_sym, slot, replacement);
    }

    template <int N> bool _init(const VtableSlotCandidates<N>& c, Fn replacement) {
        int slot = find_vtable_slot(c);
        if (slot < 0) return false;
        for (int i = 0; i < N; i++) {
            void* vtable = find_symbol(c.lib, c.candidates[i].vtable_sym);
            if (!vtable) continue;
            void* method = find_symbol(c.lib, c.candidates[i].method_sym);
            if (!method) continue;
            void** base = (void**)vtable + 2;
            if (base[slot] == method) {
                return _apply_at_slot(c.lib, c.candidates[i].vtable_sym, slot, replacement);
            }
        }
        return false;
    }

    bool _init(const SlotSpec& s, Fn replacement) {
        int slot = find_vtable_slot(s);
        if (slot < 0) return false;
        std::string vtable_sym = make_vtable_sym(s.class_name);
        return _apply_at_slot(s.lib, vtable_sym.c_str(), slot, replacement);
    }

  private:
    bool _apply_at_slot(const char* lib, const char* vtable_sym, int slot, Fn replacement) {
        void* vtable = find_symbol(lib, vtable_sym);
        if (!vtable) return false;
        void** base = (void**)vtable + 2;
        slot_ptr = base + slot;
        slot_ptr_saved_ = slot_ptr;
        orig = (Fn)*slot_ptr;
        repl_ = replacement;
        if (!query_page_protection(slot_ptr, &restore_prot_)) {
            slot_ptr = nullptr;
            slot_ptr_saved_ = nullptr;
            orig = nullptr;
            repl_ = nullptr;
            restore_prot_ = 0;
            return false;
        }
        if (!make_writable(slot_ptr, sizeof(void*))) {
            slot_ptr = nullptr;
            slot_ptr_saved_ = nullptr;
            orig = nullptr;
            repl_ = nullptr;
            restore_prot_ = 0;
            return false;
        }
        detail::atomic_store_ptr(slot_ptr, (void*)replacement);
        bool restored = restore_protection(slot_ptr, sizeof(void*), restore_prot_);
        if (!restored) {
            HP_ERR("VtablePatch::_init: failed to restore protection for slot %p", (void*)slot_ptr);
            detail::atomic_store_ptr(slot_ptr, (void*)orig);
            slot_ptr = nullptr;
            slot_ptr_saved_ = nullptr;
            orig = nullptr;
            repl_ = nullptr;
            restore_prot_ = 0;
            return false;
        }
        HP_INFO("VtablePatch: applied %s slot %d → %p (was %p)", vtable_sym, slot,
                (void*)replacement, (void*)orig);
        detail::registry_add(detail::PatchType::Vtable, vtable_sym, slot_ptr, (void*)orig,
                             (void*)replacement);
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
    void** fake_vtable = nullptr; // points to function-slot 0 of the copy (vptr value)
    void** orig_vtable = nullptr;
    void*** vptr_loc = nullptr;
    void*** vptr_loc_saved_ = nullptr; // never cleared — used by apply()
    int nslots_ = 0;
    void* orig = nullptr; // original fn at the patched slot (single-slot convenience)
    bool dirty_ = false;
    bool installed_ = false;
    // Raw allocation base — includes the 2-word Itanium prefix (offset-to-top + RTTI)
    // that precedes the function-slot array. UBSan validates vptr[-1] (RTTI), so the
    // prefix must be copied into the fake vtable to keep vptr[-1] valid.
    void** fake_vtable_alloc_ = nullptr;

    ~InstanceVtablePatch() {
        revert(); // restore vptr before freeing the fake vtable
        free(fake_vtable_alloc_);
        fake_vtable = nullptr;
        fake_vtable_alloc_ = nullptr;
    }

    void revert_base() override { revert(); }
    bool is_active_base() const override { return is_active(); }

    // Re-apply after revert() — uses saved vptr_loc and existing fake_vtable
    bool apply() {
        if (is_active()) return true;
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
        if (!patch_slot(slot, replacement)) {
            free(fake_vtable_alloc_);
            fake_vtable_alloc_ = nullptr;
            fake_vtable = nullptr;
            return false;
        }
        orig = orig_vtable ? orig_vtable[slot] : nullptr;
        commit(obj);
        detail::registry_add(detail::PatchType::Instance, "InstanceVtablePatch", vptr_loc_saved_,
                             orig, replacement);
        return true;
    }

    // Single-slot convenience, VtableSlot descriptor (preferred)
    bool apply(void* obj, const VtableSlot& slot, void* replacement, int nslots = 64) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return apply(obj, actual, replacement, nslots);
    }

    // Single-slot convenience, VtableSlotCandidates (cross-JDK)
    template <int N>
    bool apply(void* obj, const VtableSlotCandidates<N>& slot, void* replacement, int nslots = 64) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return apply(obj, actual, replacement, nslots);
    }

    bool prepare(void* obj, int nslots = 64) {
        if (fake_vtable) {
            HP_ERR("InstanceVtablePatch::prepare: patch already prepared");
            return false;
        }
        // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Assign) - vptr set by the C++ runtime
        orig_vtable = *(void***)obj;
        vptr_loc = (void***)obj;
        nslots_ = nslots;
        dirty_ = false;
        installed_ = false;
        // Allocate nslots + 2 words: 2-word Itanium ABI prefix (offset-to-top + RTTI)
        // followed by nslots function pointers. UBSan validates vptr[-1] (the RTTI
        // pointer), so we must copy the prefix to keep virtual calls UBSan-clean.
        fake_vtable_alloc_ = (void**)malloc((size_t)(nslots + 2) * sizeof(void*));
        if (!fake_vtable_alloc_) {
            HP_ERR("InstanceVtablePatch::prepare: malloc(%d slots) failed", nslots);
            return false;
        }
        memcpy(fake_vtable_alloc_, orig_vtable - 2, (size_t)(nslots + 2) * sizeof(void*));
        fake_vtable = fake_vtable_alloc_ + 2; // vptr points to slot 0, not the prefix
        HP_DBG("InstanceVtablePatch::prepare: obj=%p nslots=%d vtable_copy=%p", obj, nslots,
               (void*)fake_vtable);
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
        HP_DBG("InstanceVtablePatch::patch_slot: slot %d → %p (was %p)", slot, fn,
               fake_vtable[slot]);
        fake_vtable[slot] = fn;
        dirty_ = false;
        for (int i = 0; i < nslots_; ++i) {
            // orig_vtable is always set when fake_vtable is (same prepare() call)
            // NOLINTNEXTLINE(clang-analyzer-core.NullDereference)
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

    // VtableSlotCandidates — finds actual slot from candidates, then patches
    template <int N> bool patch_slot(const VtableSlotCandidates<N>& slot, void* fn) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return patch_slot(actual, fn);
    }

    // SlotSpec — finds actual slot by demangled-name scan, then patches
    bool patch_slot(const SlotSpec& slot, void* fn) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        return patch_slot(actual, fn);
    }

    // Typed patch_slot — stores original fn pointer in orig, no void* cast needed
    template <typename Fn> bool patch_slot(const SlotSpec& slot, Fn fn) {
        static_assert(std::is_pointer<Fn>::value, "patch_slot: fn must be a function pointer");
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
        if (orig_vtable && actual < nslots_) orig = orig_vtable[actual];
        return patch_slot(actual, (void*)fn);
    }

    // Single-slot apply via SlotSpec: auto-size, find slot, patch, commit — one call
    template <typename Fn> bool apply(void* obj, const SlotSpec& slot, Fn fn) {
        static_assert(std::is_pointer<Fn>::value, "apply: fn must be a function pointer");
        if (!prepare(obj, slot)) return false;
        int actual = find_vtable_slot(slot);
        if (actual < 0) {
            free(fake_vtable_alloc_);
            fake_vtable_alloc_ = nullptr;
            fake_vtable = nullptr;
            return false;
        }
        if (orig_vtable && actual < nslots_) orig = orig_vtable[actual];
        if (!patch_slot(actual, (void*)fn)) {
            free(fake_vtable_alloc_);
            fake_vtable_alloc_ = nullptr;
            fake_vtable = nullptr;
            return false;
        }
        commit(obj);
        detail::registry_add(detail::PatchType::Instance, slot.method_name, vptr_loc_saved_, orig,
                             (void*)fn);
        return true;
    }

    // Auto-size from vtable_nslots() using the class name in the SlotSpec
    bool prepare(void* obj, const SlotSpec& s, int headroom = 4) {
        std::string vtable_sym = make_vtable_sym(s.class_name);
        int n = vtable_nslots(s.lib, vtable_sym.c_str());
        if (n <= 0) {
            HP_ERR("InstanceVtablePatch::prepare: vtable_nslots failed for %s", vtable_sym.c_str());
            return false;
        }
        return prepare(obj, n + headroom);
    }

    void commit(void* obj) {
        if (!fake_vtable || !dirty_) return;
        if (obj != (void*)vptr_loc) {
            HP_ERR("InstanceVtablePatch::commit: object mismatch (prepared=%p commit=%p)",
                   (void*)vptr_loc, obj);
            return;
        }
        vptr_loc = (void***)obj;
        vptr_loc_saved_ = vptr_loc;
        detail::atomic_store_ptr((void***)obj, fake_vtable);
        installed_ = true;
        detail::registry_add(detail::PatchType::Instance, "InstanceVtablePatch", vptr_loc_saved_,
                             nullptr, fake_vtable);
        HP_DBG("InstanceVtablePatch::commit: obj=%p vptr → %p", obj, (void*)fake_vtable);
    }

    bool revert() {
        bool reverted = false;
        if (vptr_loc && orig_vtable) {
            detail::atomic_store_ptr(vptr_loc, orig_vtable);
            HP_DBG("InstanceVtablePatch::revert: vptr restored to %p", (void*)orig_vtable);
            reverted = true;
        }
        if (vptr_loc_saved_) detail::registry_deactivate_by_slot(vptr_loc_saved_);
        vptr_loc = nullptr;
        installed_ = false;
        // vptr_loc_saved_ intentionally NOT cleared — needed for apply()
        // orig_vtable intentionally NOT cleared — needed for saved_slot() and re-apply metadata
        // fake_vtable intentionally NOT freed here — freed in destructor, needed for re-apply
        // nslots_ intentionally NOT cleared — paired with preserved orig_vtable/fake_vtable state
        return reverted;
    }

    // abandon() — dispose of this patch WITHOUT restoring the original vptr.
    // Use when the patched object is already gone (e.g. a JavaThread the JVM
    // deleted after its ThreadEnd event was missed during VM shutdown):
    // writing the vptr into that object would be a use-after-free write. The
    // dead object still points at our fake vtable copy, but both vanish
    // together. The destructor stays safe: revert() sees vptr_loc == nullptr.
    void abandon() {
        if (vptr_loc_saved_) detail::registry_deactivate_by_slot(vptr_loc_saved_);
        vptr_loc = nullptr;
        installed_ = false;
    }

    // shutdown() — call from VMDeath instead of revert().
    // Reverts the patch AND disarms the destructor by zeroing vptr_loc_saved_,
    // so that the inevitable static-destructor call at program exit is a no-op.
    //
    // WHY THIS IS NEEDED: if this object is a file-scope static, its destructor
    // fires during CRT teardown, after the function-local static g_registry() may
    // already have been destroyed. The destructor calls revert() -> registry_deactivate
    // -> mutex lock -> crash ("mutex lock failed: Invalid argument").
    // shutdown() prevents that second revert() by leaving vptr_loc_saved_ == nullptr.
    void shutdown() {
        revert();
        vptr_loc_saved_ = nullptr;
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

#ifdef __APPLE__
/*
 * patch_text_bytes_macos(fn, bytes, len)
 *
 * Write `len` bytes into a function living in a signed binary's __TEXT segment
 * on macOS aarch64. The naive path (vm_protect to add VM_PROT_WRITE) fails on
 * Apple Silicon: the page's MAXIMUM protection is R-X, so vm_protect can never
 * add write to an already-mapped __TEXT page (verified: kr=KERN_INVALID_ARGUMENT
 * for both RWX and RW, even on a process's own code).
 *
 * The standard self-patch workaround is a copy-on-write remap: copy the page
 * into a fresh RW region, apply the edit, flip the copy to R-X, then vm_remap
 * it back OVER the original page with VM_FLAGS_OVERWRITE. The remapped page
 * carries max-protection RWX, so afterwards revert()/apply() can write it with
 * the ordinary make_text_writable() + memcpy path.
 *
 * The remapped page keeps the same address, so all callers, saved return
 * addresses and the bounce stub (which jumps to fn+len) keep working.
 *
 * Returns true on success. Falls back to make_text_writable+memcpy first so
 * this is a no-op change wherever the simple path already works (e.g. if the
 * target was remapped once before, or on a build that permits RW __TEXT).
 */
inline bool patch_text_bytes_macos(void* fn, const uint8_t* bytes, size_t len) {
    mach_port_t task = mach_task_self();
    vm_address_t page = (vm_address_t)fn & ~((vm_address_t)vm_page_size - 1);
    vm_size_t page_off = (vm_address_t)fn - page;

    // Fast path: ordinary write if the page is already writable. A signed
    // binary's __TEXT page reports max-protection R-X on Apple Silicon, so this
    // probe usually fails (kr=2) and we fall through to the COW remap — mute the
    // expected ERR so it doesn't read as a real failure.
    {
        int saved_level = hp::g_log_level;
        hp::g_log_level = -1;
        bool fast = make_text_writable(fn, len);
        hp::g_log_level = saved_level;
        if (fast) {
            memcpy(fn, bytes, len);
            sys_icache_invalidate(fn, len);
            restore_protection(fn, len, VM_PROT_READ | VM_PROT_EXECUTE);
            return true;
        }
    }

    // COW-remap path. Patch must not cross a page boundary (len <= 16 and the
    // trampoline is always written at a 16-byte-aligned function entry).
    if (page_off + len > (vm_size_t)vm_page_size) {
        HP_ERR("patch_text_bytes_macos: patch crosses page boundary (off=%zu len=%zu)",
               (size_t)page_off, len);
        return false;
    }

    vm_address_t copy = 0;
    if (vm_allocate(task, &copy, vm_page_size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
        HP_ERR("patch_text_bytes_macos: vm_allocate for COW copy failed");
        return false;
    }
    memcpy((void*)copy, (void*)page, vm_page_size); // snapshot original page
    memcpy((void*)(copy + page_off), bytes, len);   // apply the edit
    if (vm_protect(task, copy, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE) !=
        KERN_SUCCESS) {
        HP_ERR("patch_text_bytes_macos: vm_protect(RX) on COW copy failed");
        vm_deallocate(task, copy, vm_page_size);
        return false;
    }
    vm_prot_t cur = 0, max = 0;
    vm_address_t dest = page;
    kern_return_t kr = vm_remap(task, &dest, vm_page_size, 0, VM_FLAGS_OVERWRITE, task, copy, TRUE,
                                &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) {
        HP_ERR("patch_text_bytes_macos: vm_remap(OVERWRITE) failed (kr=%d)", (int)kr);
        vm_deallocate(task, copy, vm_page_size);
        return false;
    }
    sys_icache_invalidate(fn, len);
    return true;
}
#endif // __APPLE__

template <typename Fn> struct InlinePatch : detail::PatchBase {
    static_assert(std::is_pointer<Fn>::value, "InlinePatch: Fn must be a function pointer type");

    Fn orig = nullptr;           // bounce stub typed as Fn — call to reach original
    void* fn_ = nullptr;         // patched function address (nullptr after revert)
    void* fn_saved_ = nullptr;   // permanent copy for re-apply
    void* repl_saved_ = nullptr; // replacement stored for re-apply
    void* bounce_ = nullptr;     // bounce stub page
    uint8_t saved_[32] = {};     // original saved bytes (16 on aarch64, up to 32 on x86_64)
    int saved_len_ = 16;         // actual number of bytes saved/overwritten

    bool is_active() const { return fn_ != nullptr; }
    void revert_base() override { revert(); }
    bool is_active_base() const override { return is_active(); }

    bool _init(const FnSpec& s, Fn replacement) {
        void* addr = find_fn_by_demangled(s);
        if (!addr) return false;
        std::string label = std::string(s.class_name) + "::" + s.method_name;
        return _init_at(addr, label.c_str(), replacement);
    }

    bool _init(const char* lib, const char* sym, Fn replacement) {
        void* addr = find_symbol(lib, sym);
        if (!addr) {
            HP_ERR("InlinePatch: symbol '%s' not found in '%s'", sym, lib);
            return false;
        }
        return _init_at(addr, sym, replacement);
    }

  private:
    bool _init_at(void* fn_addr, const char* label, Fn replacement) {
        fn_ = fn_addr;
        fn_saved_ = fn_addr;
        repl_saved_ = (void*)replacement;

        // Always allocate bounce stub
#ifdef __APPLE__
        mach_port_t task = mach_task_self();
        vm_address_t vm_addr = 0;
        kern_return_t kr = vm_allocate(task, &vm_addr, 4096, VM_FLAGS_ANYWHERE);
        if (kr != KERN_SUCCESS) {
            HP_ERR("InlinePatch: vm_allocate for bounce stub failed: %d", kr);
            fn_ = nullptr;
            return false;
        }
        bounce_ = (void*)vm_addr;
#else
        void* p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            HP_ERR("InlinePatch: mmap for bounce stub failed: %d", errno);
            fn_ = nullptr;
            return false;
        }
        bounce_ = p;
#endif

#ifdef __APPLE__
        // On macOS aarch64 a signed binary's __TEXT page cannot be made writable
        // in place (max protection is R-X), so make_text_writable() fails. Read the
        // original bytes directly (the page is readable) and write the trampoline
        // via patch_text_bytes_macos(), which COW-remaps the page.
        saved_len_ = 16;
        memcpy(saved_, fn_, saved_len_);
        {
            uint8_t stub[16];
            _build_trampoline((void*)replacement, stub);
            if (!patch_text_bytes_macos(fn_, stub, saved_len_)) {
                vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
                bounce_ = nullptr;
                fn_ = nullptr;
                return false;
            }
        }
#else
        if (!make_text_writable(fn_, 16)) {
            munmap(bounce_, 4096);
            bounce_ = nullptr;
            fn_ = nullptr;
            return false;
        }

        // Compute how many bytes we need to copy and restore.
        // On x86_64 we must cover a complete instruction boundary at >= 16 bytes
        // (the full trampoline including NOP padding is 16 bytes).  If the
        // prologue cannot be decoded we refuse: overwriting 16 bytes that end
        // mid-instruction would corrupt the function.
#if defined(__x86_64__)
        {
            int boundary = detail::x86::insn_boundary((const uint8_t*)fn_, 16, 32);
            if (boundary <= 0 || boundary > 32) {
                HP_ERR("InlinePatch: cannot decode the prologue of '%s' @ %p — not patching", label,
                       fn_);
                munmap(bounce_, 4096);
                bounce_ = nullptr;
                fn_ = nullptr;
                return false;
            }
            saved_len_ = boundary;
        }
        if (!make_text_writable(fn_, saved_len_)) {
            munmap(bounce_, 4096);
            bounce_ = nullptr;
            fn_ = nullptr;
            return false;
        }
#else
        saved_len_ = 16;
#endif

        memcpy(saved_, fn_, saved_len_);
        _write_trampoline((void*)replacement);
#endif

#ifdef __APPLE__
        // patch_text_bytes_macos already invalidated the icache and set R-X.
#else
        __builtin___clear_cache((char*)fn_, (char*)fn_ + saved_len_);
        restore_protection(fn_, saved_len_, PROT_READ | PROT_EXEC);
#endif

        HP_INFO("InlinePatch: patched %s @ %p → %p", label, fn_, (void*)replacement);
        detail::registry_add(detail::PatchType::Inline, label, fn_saved_, fn_saved_,
                             (void*)replacement);

        if (!_write_bounce()) {
            if (make_text_writable(fn_, saved_len_)) {
                memcpy(fn_, saved_, saved_len_);
#ifdef __APPLE__
                sys_icache_invalidate(fn_, saved_len_);
                if (!restore_protection(fn_, saved_len_, VM_PROT_READ | VM_PROT_EXECUTE))
                    restore_protection(fn_, saved_len_,
                                       VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
                __builtin___clear_cache((char*)fn_, (char*)fn_ + saved_len_);
                restore_protection(fn_, saved_len_, PROT_READ | PROT_EXEC);
#endif
            }
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
            detail::registry_deactivate_by_slot(fn_saved_);
            fn_ = nullptr;
            return false;
        }
        orig = (Fn)bounce_;
        HP_DBG("InlinePatch: bounce stub @ %p", bounce_);
        return true;
    }

  public:
    void revert() {
        if (!fn_) return;
#ifdef __APPLE__
        // Route through patch_text_bytes_macos(): after the initial COW remap the
        // page is writable via the remap path even when a direct vm_protect(RWX)
        // fails, so revert reliably restores the original bytes (rule 6).
        if (!patch_text_bytes_macos(fn_, saved_, saved_len_)) {
            HP_ERR(
                "InlinePatch::revert: patch_text_bytes_macos failed for %p — patch remains active",
                fn_);
            return;
        }
#else
        if (!make_text_writable(fn_, saved_len_)) {
            HP_ERR("InlinePatch::revert: make_text_writable failed for %p — patch remains active",
                   fn_);
            return;
        }
        memcpy(fn_, saved_, saved_len_);
        __builtin___clear_cache((char*)fn_, (char*)fn_ + saved_len_);
        restore_protection(fn_, saved_len_, PROT_READ | PROT_EXEC);
#endif
        HP_DBG("InlinePatch: reverted @ %p", fn_);
        if (bounce_) {
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
        }
        orig = nullptr;
        fn_ = nullptr;
        detail::registry_deactivate_by_slot(fn_saved_);
        // fn_saved_ and repl_saved_ intentionally kept for re-apply
    }

    bool apply() {
        if (is_active()) return true;
        if (!fn_saved_ || !repl_saved_) return false;
        fn_ = fn_saved_;

        // Re-allocate bounce stub
#ifdef __APPLE__
        mach_port_t task = mach_task_self();
        vm_address_t addr = 0;
        kern_return_t kr = vm_allocate(task, &addr, 4096, VM_FLAGS_ANYWHERE);
        if (kr != KERN_SUCCESS) {
            fn_ = nullptr;
            return false;
        }
        bounce_ = (void*)addr;
#else
        void* p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            fn_ = nullptr;
            return false;
        }
        bounce_ = p;
#endif

        if (!make_text_writable(fn_, saved_len_)) {
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
            fn_ = nullptr;
            return false;
        }
        _write_trampoline(repl_saved_);
        bool restored = false;
#ifdef __APPLE__
        sys_icache_invalidate(fn_, saved_len_);
        restored = restore_protection(fn_, saved_len_, VM_PROT_READ | VM_PROT_EXECUTE);
        if (!restored)
            restored =
                restore_protection(fn_, saved_len_, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
        __builtin___clear_cache((char*)fn_, (char*)fn_ + saved_len_);
        restored = restore_protection(fn_, saved_len_, PROT_READ | PROT_EXEC);
#endif
        if (!restored) {
            if (make_text_writable(fn_, saved_len_)) {
                memcpy(fn_, saved_, saved_len_);
#ifdef __APPLE__
                sys_icache_invalidate(fn_, saved_len_);
                if (!restore_protection(fn_, saved_len_, VM_PROT_READ | VM_PROT_EXECUTE))
                    restore_protection(fn_, saved_len_,
                                       VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
                __builtin___clear_cache((char*)fn_, (char*)fn_ + saved_len_);
                restore_protection(fn_, saved_len_, PROT_READ | PROT_EXEC);
#endif
            }
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
            fn_ = nullptr;
            HP_ERR("InlinePatch::apply: failed to restore protection for fn %p", fn_saved_);
            return false;
        }
        if (!_write_bounce()) {
            if (make_text_writable(fn_, saved_len_)) {
                memcpy(fn_, saved_, saved_len_);
#ifdef __APPLE__
                sys_icache_invalidate(fn_, saved_len_);
                if (!restore_protection(fn_, saved_len_, VM_PROT_READ | VM_PROT_EXECUTE))
                    restore_protection(fn_, saved_len_,
                                       VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
                __builtin___clear_cache((char*)fn_, (char*)fn_ + saved_len_);
                restore_protection(fn_, saved_len_, PROT_READ | PROT_EXEC);
#endif
            }
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
            fn_ = nullptr;
            return false;
        }
        orig = (Fn)bounce_;
        detail::registry_reactivate_by_slot(fn_saved_);
        return true;
    }

  private:
    // Build the 16-byte entry trampoline that redirects fn_ to `replacement`.
    // Fills `stub` only — the write to fn_ is done by the caller so the macOS
    // path can route it through patch_text_bytes_macos() (COW remap).
    void _build_trampoline(void* replacement, uint8_t stub[16]) {
#if defined(__aarch64__)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9 = 0xD61F0120u;
        uint64_t target = (uint64_t)replacement;
        memcpy(stub + 0, &ldr_x9, 4);
        memcpy(stub + 4, &br_x9, 4);
        memcpy(stub + 8, &target, 8);
#elif defined(__x86_64__)
        stub[0] = 0x48;
        stub[1] = 0xB8;
        uint64_t target = (uint64_t)replacement;
        memcpy(stub + 2, &target, 8);
        stub[10] = 0xFF;
        stub[11] = 0xE0;
        stub[12] = 0x90;
        stub[13] = 0x90;
        stub[14] = 0x90;
        stub[15] = 0x90;
#else
#error "InlinePatch: unsupported architecture"
#endif
    }

    void _write_trampoline(void* replacement) {
        uint8_t stub[16];
        _build_trampoline(replacement, stub);
        memcpy(fn_, stub, 16);
    }

    bool _write_bounce() {
#ifdef __APPLE__
        mach_port_t task = mach_task_self();
        if (vm_protect(task, (vm_address_t)bounce_, 4096, false, VM_PROT_READ | VM_PROT_WRITE) !=
            KERN_SUCCESS) {
            HP_ERR("InlinePatch: vm_protect(RW) for bounce stub failed @ %p", bounce_);
            return false;
        }
#else
        if (mprotect(bounce_, 4096, PROT_READ | PROT_WRITE) != 0) {
            HP_ERR("InlinePatch: mprotect(RW) for bounce stub failed @ %p (errno=%d)", bounce_,
                   errno);
            return false;
        }
#endif

        uint8_t* p = (uint8_t*)bounce_;
#if defined(__x86_64__)
        // On x86_64, the saved bytes may contain PC-relative instructions
        // (call rel32, jmp rel32, short jmp, Jcc) that must be patched for
        // the new bounce page address.  relocate_insns handles these.
        int relocated = detail::x86::relocate_insns(saved_, (uintptr_t)fn_, p, (uintptr_t)p,
                                                    saved_len_, 4096 - 12);
        if (relocated < 0) {
            HP_ERR("InlinePatch: relocate_insns failed for bounce @ %p", fn_);
            return false;
        }
        uint64_t resume = (uint64_t)fn_ + saved_len_;
        p[relocated + 0] = 0x48;
        p[relocated + 1] = 0xB8;
        memcpy(p + relocated + 2, &resume, 8);
        p[relocated + 10] = 0xFF;
        p[relocated + 11] = 0xE0;
        __builtin___clear_cache((char*)bounce_, (char*)bounce_ + relocated + 12);
#elif defined(__aarch64__)
        memcpy(p, saved_, saved_len_); // original saved bytes (instruction-aligned)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9 = 0xD61F0120u;
        uint64_t resume = (uint64_t)fn_ + saved_len_;
        memcpy(p + saved_len_, &ldr_x9, 4);
        memcpy(p + saved_len_ + 4, &br_x9, 4);
        memcpy(p + saved_len_ + 8, &resume, 8);
        __builtin___clear_cache((char*)bounce_, (char*)bounce_ + saved_len_ + 16);
#endif
#ifdef __APPLE__
        if (vm_protect(task, (vm_address_t)bounce_, 4096, false, VM_PROT_READ | VM_PROT_EXECUTE) !=
            KERN_SUCCESS) {
            HP_ERR("InlinePatch: vm_protect(RX) for bounce stub failed @ %p", bounce_);
            return false;
        }
#else
        if (mprotect(bounce_, 4096, PROT_READ | PROT_EXEC) != 0) {
            HP_ERR("InlinePatch: mprotect(RX) for bounce stub failed @ %p (errno=%d)", bounce_,
                   errno);
            return false;
        }
#endif
        return true;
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
 * STATIC OBJECT LIFETIME HAZARD
 * ───────────────────────────────
 * When AgentContext (or a standalone InstanceVtablePatch) is a file-scope
 * static, its destructor fires during CRT teardown — after the function-local
 * static g_registry() may already have been destroyed.  The destructor calls
 * revert_all() → registry_deactivate → mutex lock → crash:
 *   "mutex lock failed: Invalid argument"
 *
 * Fix: call shutdown() from VMDeath.  shutdown() reverts all patches AND
 * disarms the destructor, so the later static-destructor call is a no-op.
 * Do the same for any standalone InstanceVtablePatch statics.
 *
 * Typical VMDeath pattern:
 *
 *   static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
 *       g_instance_patch.shutdown();  // reverts + disarms
 *       g_ctx.shutdown();             // reverts + disarms
 *   }
 *
 * Typical usage:
 *
 *   static hp::AgentContext g_ctx("my-agent");
 *
 *   JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
 *       hp::g_log_level = hp::parse_log_level(options);
 *       auto& p = g_ctx.patch_vtable(HP_SLOT(VM_GC, doit), my_doit);
 *       if (!g_ctx.ok()) return JNI_ERR;
 *       g_orig_doit = p.orig;
 *       return JNI_OK;
 *   }
 */
struct AgentContext {
    explicit AgentContext(const char* name) : name_(name) { init_logging(); }

    ~AgentContext() { shutdown(); }

    AgentContext(const AgentContext&) = delete;
    AgentContext& operator=(const AgentContext&) = delete;
    AgentContext(AgentContext&&) = delete;
    AgentContext& operator=(AgentContext&&) = delete;

    template <typename Fn>
    VtablePatch<Fn>& patch_vtable(const char* lib, const char* vtable_sym, const char* method_sym,
                                  Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_vtable: Fn must be a function pointer");
        auto* p = new VtablePatch<Fn>();
        bool ok = p->_init(lib, vtable_sym, method_sym, replacement);
        _register(p, ok, vtable_sym);
        return *p;
    }

    template <typename Fn, int N>
    VtablePatch<Fn>& patch_vtable(const VtableSlotCandidates<N>& candidates, Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_vtable: Fn must be a function pointer");
        auto* p = new VtablePatch<Fn>();
        bool ok = p->_init(candidates, replacement);
        _register(p, ok, candidates.description);
        return *p;
    }

    // SlotSpec overload — Fn deduced from replacement, no explicit <Fn> needed
    template <typename Fn> VtablePatch<Fn>& patch_vtable(const SlotSpec& spec, Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_vtable: Fn must be a function pointer");
        auto* p = new VtablePatch<Fn>();
        bool ok = p->_init(spec, replacement);
        _register(p, ok, spec.method_name);
        return *p;
    }

    template <typename Fn>
    InlinePatch<Fn>& patch_inline(const char* lib, const char* sym, Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_inline: Fn must be a function pointer");
        auto* p = new InlinePatch<Fn>();
        bool ok = p->_init(lib, sym, replacement);
        _register(p, ok, sym);
        return *p;
    }

    // FnSpec overload — Fn deduced from replacement, no mangled name needed
    template <typename Fn> InlinePatch<Fn>& patch_inline(const FnSpec& spec, Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_inline: Fn must be a function pointer");
        auto* p = new InlinePatch<Fn>();
        bool ok = p->_init(spec, replacement);
        _register(p, ok, spec.method_name);
        return *p;
    }

    InstanceVtablePatch& patch_instance_vtable(void* obj, int slot, void* replacement,
                                               int nslots = 64) {
        auto* p = new InstanceVtablePatch();
        bool ok = p->apply(obj, slot, replacement, nslots);
        _register(p, ok, "InstanceVtablePatch");
        return *p;
    }

    bool ok() const { return ok_; }
    std::string_view error_message() const { return error_msg_; }

    void revert_all() {
        int reverted = 0;
        for (int i = npatch_ - 1; i >= 0; i--) {
            if (patches_[i] && patches_[i]->is_active_base()) {
                patches_[i]->revert_base();
                reverted++;
            }
        }
        // Silence the empty case: after shutdown() this fires again from the
        // static destructor with npatch_ == 0, which is pure log noise.
        if (reverted > 0 || npatch_ > 0) HP_INFO("%s: %d patches reverted", name_, reverted);
    }

    // shutdown() — call from VMDeath for all static AgentContext objects.
    // Reverts all patches and deletes owned patch objects, leaving npatch_ == 0
    // so the destructor's shutdown() call at program exit is a no-op.
    // See the class comment above for why this is required.
    void shutdown() {
        revert_all();
        for (int i = 0; i < npatch_; i++) {
            delete patches_[i];
            patches_[i] = nullptr;
        }
        npatch_ = 0;
    }

  private:
    static constexpr int kMaxPatches = 65;
    const char* name_;
    bool ok_ = true;
    const char* error_msg_ = "";
    detail::PatchBase* patches_[kMaxPatches] = {};
    int npatch_ = 0;

    void _register(detail::PatchBase* p, bool patch_ok, const char* sym) {
        if (npatch_ < kMaxPatches) {
            patches_[npatch_++] = p;
        } else {
            HP_ERR("%s: patch limit (%d) exceeded for %s — patch will leak (programming error)",
                   name_, kMaxPatches, sym ? sym : "?");
            // Don't delete p — caller holds a reference to it. Intentional leak.
            // Mark context as failed.
            if (ok_) {
                ok_ = false;
                error_msg_ = sym ? sym : "limit exceeded";
            }
            return;
        }
        if (!patch_ok && ok_) {
            ok_ = false;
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
        for (int i = 0; i < snap_count; i++)
            snapshot[i] = r.entries[i];
    }

    HP_INFO("=== patch inventory ===");
    int active = 0;
    for (int i = 0; i < snap_count; i++) {
        const auto& e = snapshot[i];
        if (!e.active) continue;
        active++;
        const char* type_str = e.type == detail::PatchType::Vtable   ? "VtablePatch  "
                               : e.type == detail::PatchType::Inline ? "InlinePatch  "
                                                                     : "InstancePatch";
        HP_INFO("  [%d] [ACTIVE] %s  %s  slot=%p orig=%p repl=%p", i, type_str, e.sym ? e.sym : "?",
                e.slot_ptr, e.orig_addr, e.repl_addr);
    }
    HP_INFO("=== %d active patches ===", active);
}

} // namespace hp

// ─────────────────────────────────────────────────────────────────────────────
// HP_SLOT / HP_SLOT_ARGS / HP_SLOT_IN — construct hp::SlotSpec literals
// ─────────────────────────────────────────────────────────────────────────────
//
// HP_SLOT(ClassName, method_name)
//   Matches the first overload of method_name in ClassName.
//   Default lib is "libjvm".
//
// HP_SLOT_ARGS(ClassName, method_name, arg_types...)
//   Matches the overload whose demangled signature contains arg_types.
//   e.g. HP_SLOT_ARGS(G1CollectedHeap, collect, GCCause::Cause)
//
// HP_SLOT_IN(lib, ClassName, method_name)
//   Like HP_SLOT but with an explicit library name.
//
// All three produce an hp::SlotSpec literal — zero runtime cost at
// definition time; the vtable scan happens on first use.

#define HP_SLOT(cls, method)                                                                       \
    hp::SlotSpec {                                                                                 \
        "libjvm", #cls, #method, nullptr                                                           \
    }

#define HP_SLOT_ARGS(cls, method, ...)                                                             \
    hp::SlotSpec {                                                                                 \
        "libjvm", #cls, #method, #__VA_ARGS__                                                      \
    }

#define HP_SLOT_IN(lib, cls, method)                                                               \
    hp::SlotSpec {                                                                                 \
        lib, #cls, #method, nullptr                                                                \
    }

#define HP_VTABLE(cls) hp::vtable_symbol(#cls)

// HP_SLOT_INHERITED(cls, method_cls, method) — scan the vtable of `cls` for a
// slot whose implementation is inherited (not overridden) from `method_cls`.
// E.g. JfrStartFlightRecordingDCmd's execute() slot points to JfrDCmd::execute.
#define HP_SLOT_INHERITED(cls, method_cls, method)                                                 \
    hp::SlotSpec {                                                                                 \
        "libjvm", #cls, #method, nullptr, #method_cls                                              \
    }
#define HP_SLOT_INHERITED_ARGS(cls, method_cls, method, ...)                                       \
    hp::SlotSpec {                                                                                 \
        "libjvm", #cls, #method, #__VA_ARGS__, #method_cls                                         \
    }

// ─────────────────────────────────────────────────────────────────────────────
// HP_FN / HP_FN_IN — construct hp::FnSpec literals for InlinePatch
// ─────────────────────────────────────────────────────────────────────────────
//
// HP_FN(ClassName, method_name)
//   Locates a non-virtual member function by demangled name at runtime.
//   No mangled symbol string needed.  Default lib is "libjvm".
//   Matches the first overload of method_name in the symbol table.
//   e.g.  g_ctx.patch_inline(HP_FN(JfrChunkWriter, close), my_hook)
//
// HP_FN_ARGS(ClassName, method_name, arg_types...)
//   Like HP_FN but requires the demangled signature to contain arg_types
//   at/after the '(' of the parameter list — always use this (or verify the
//   method has a single overload) when converting a symbol with arguments.
//   Verify arg_types against the platform demangler's actual output, e.g.
//   HP_FN_ARGS(Method, set_not_compilable, char const*, int, bool)
//
// HP_FN_IN / HP_FN_IN_ARGS(lib, ...)
//   Like HP_FN / HP_FN_ARGS but with an explicit library name.
//
// All produce an hp::FnSpec literal — zero runtime cost at definition time;
// the demangled-name scan happens on first use in _init.

#define HP_FN(cls, method)                                                                         \
    hp::FnSpec {                                                                                   \
        "libjvm", #cls, #method                                                                    \
    }

#define HP_FN_ARGS(cls, method, ...)                                                               \
    hp::FnSpec {                                                                                   \
        "libjvm", #cls, #method, #__VA_ARGS__                                                      \
    }

#define HP_FN_IN(lib, cls, method)                                                                 \
    hp::FnSpec {                                                                                   \
        lib, #cls, #method                                                                         \
    }

#define HP_FN_IN_ARGS(lib, cls, method, ...)                                                       \
    hp::FnSpec {                                                                                   \
        lib, #cls, #method, #__VA_ARGS__                                                           \
    }
