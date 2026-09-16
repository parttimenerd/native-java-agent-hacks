/*
 * jit-logger — educational vtable hack
 *
 * Patches C2Compiler::compile_method() (slot 4) to log every JIT compilation:
 * class::method name, entry BCI, and whether code is being installed.
 * Calls through to the original — compilation proceeds normally.
 *
 * This is educational: it exposes the single vtable dispatch point through
 * which ALL C2 tier-4 compilation decisions flow.  Every method the JVM
 * decides to JIT-compile passes through this one slot.
 *
 * We use ciMethod::print_short_name(outputStream*) with a stack-allocated
 * stringStream to capture the name without heap allocation.
 *
 * Category: 🎓 Educational
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <atomic>
#include <string.h>

// ── opaque ci types ───────────────────────────────────────────────────────
struct ciEnv;
struct ciMethod;
struct DirectiveSet;

// stringStream with fixed buffer: stringStream(char* buf, size_t len)
// We use this to capture print_short_name output without heap alloc.
// The object layout has a vtable pointer we can't set from outside libjvm,
// so we call print_short_name via a function pointer resolved at load time.

using compile_method_fn_t    = void(*)(void*, ciEnv*, ciMethod*, int, bool, DirectiveSet*);
// print_short_name(outputStream*) — we pass tty (global outputStream*)
using print_short_name_fn_t  = void(*)(ciMethod*, void* stream);
using get_tty_fn_t           = void**();  // tty is a global: outputStream* tty

// ── globals ───────────────────────────────────────────────────────────────
static hp::VtablePatch          g_patch;
static compile_method_fn_t      g_orig             = nullptr;
static print_short_name_fn_t    g_print_short_name = nullptr;
static void*                    g_tty              = nullptr;
static std::atomic<uint64_t>    g_count{0};

// ── replacement ──────────────────────────────────────────────────────────
static void replacement_compile_method(void* self, ciEnv* env, ciMethod* target,
                                       int entry_bci, bool install_code,
                                       DirectiveSet* directive) {
    uint64_t n = g_count.fetch_add(1) + 1;

    // Print directly to tty via ciMethod::print_short_name if available
    if (g_print_short_name && g_tty) {
        // Use fprintf to stderr so it doesn't interleave with tty
        fprintf(stderr, "[jit-logger] #%lu  bci=%d  install=%s  method=",
                (unsigned long)n, entry_bci, install_code ? "yes" : "no");
        // print_short_name writes to the outputStream we pass
        g_print_short_name(target, g_tty);
        fprintf(stderr, "\n");
    } else {
        HP_INFO("#%lu  bci=%d  install=%s",
                (unsigned long)n, entry_bci, install_code ? "yes" : "no");
    }

    g_orig(self, env, target, entry_bci, install_code, directive);
}

// ── agent ─────────────────────────────────────────────────────────────────
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* /*vm*/, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    // Resolve ciMethod::print_short_name(outputStream*)
    g_print_short_name = (print_short_name_fn_t)
        hp::find_symbol("libjvm", "__ZN8ciMethod16print_short_nameEP12outputStream");

    // tty is a global variable in libjvm: outputStream* tty
    void** tty_ptr = (void**)hp::find_symbol("libjvm", "_ZL3tty");
    if (!tty_ptr) tty_ptr = (void**)hp::find_symbol("libjvm", "__ZL3tty");
    if (tty_ptr) g_tty = *tty_ptr;

    if (!g_print_short_name || !g_tty) {
        HP_ERR("jit-logger: could not resolve print_short_name or tty — will log without names");
        g_print_short_name = nullptr;
    }

    if (!g_patch.apply(hp::slots::C2COMPILER_COMPILE_METHOD,
                       (void*)replacement_compile_method)) {
        HP_ERR("jit-logger: vtable patch failed");
        return 1;
    }
    g_orig = (compile_method_fn_t)g_patch.orig_fn;

    HP_INFO("jit-logger: C2Compiler::compile_method patched at slot 4");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    g_patch.revert();
    HP_INFO("jit-logger: %lu compilations observed; patch reverted",
            (unsigned long)g_count.load());
}
