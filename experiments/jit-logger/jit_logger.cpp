/*
 * jit-logger — educational vtable hack
 *
 * Patches C2Compiler::compile_method() (vtable slot resolved at load time;
 * slot 4 on SapMachine 25) to log every C2 compilation: class::method name,
 * entry BCI (-1 = normal compile, >= 0 = OSR compile at that loop header) and
 * whether code is being installed. Calls through to the original —
 * compilation proceeds normally. C1 compilations are not seen.
 *
 * Output: "[jit-logger] #N  bci=B  install=yes|no  method=" goes to stderr,
 * the method name itself is printed by ciMethod::print_short_name() into the
 * JVM's `tty` stream (stdout), then the newline goes to stderr again. Merge
 * both streams (2>&1) for intact lines.
 *
 * Category: 🎓 Educational
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <atomic>
#include <pthread.h>
#include <string.h>

// 'static outputStream* tty' — internal-linkage mangling; the two underscore
// forms are different probes (rule 9), so try both.
HP_MANGLE(tty_static_elf, "_ZL3tty");    // ::tty (internal linkage), ELF form
HP_MANGLE(tty_static_macho, "__ZL3tty"); // ::tty (internal linkage), Mach-O form

// ── opaque ci types ───────────────────────────────────────────────────────
struct ciEnv;
struct ciMethod;
struct DirectiveSet;

using compile_method_fn_t = void (*)(void*, ciEnv*, ciMethod*, int, bool, DirectiveSet*);
// print_short_name(outputStream*) — we pass tty (global outputStream*)
using print_short_name_fn_t = void (*)(ciMethod*, void* stream);

// ── globals ───────────────────────────────────────────────────────────────
static hp::AgentContext g_ctx("jit-logger");
static compile_method_fn_t g_orig = nullptr;
static print_short_name_fn_t g_print_short_name = nullptr;
static void* g_tty = nullptr;
static std::atomic<uint64_t> g_count{0};
// Serializes the 3-step record emission (prefix → name via tty → newline) so
// parallel C2 compiler threads can't merge two records into one stderr line.
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;

// ── replacement ──────────────────────────────────────────────────────────
static void replacement_compile_method(void* self, ciEnv* env, ciMethod* target, int entry_bci,
                                       bool install_code, DirectiveSet* directive) {
    uint64_t n = g_count.fetch_add(1) + 1;

    // compile_method runs on a CompilerThread outside any safepoint and
    // without JVM locks held, so plain stdio is acceptable here (rule 8).
    if (g_print_short_name && g_tty) {
        // The mutex keeps the prefix/name/newline triple of one record
        // adjacent — without it two compiler threads' prefixes merge into a
        // single line.
        pthread_mutex_lock(&g_log_lock);
        fprintf(stderr, "[jit-logger] #%lu  bci=%d  install=%s  method=", (unsigned long)n,
                entry_bci, install_code ? "yes" : "no");
        g_print_short_name(target, g_tty); // name -> tty (stdout)
        fprintf(stderr, "\n");
        pthread_mutex_unlock(&g_log_lock);
    } else {
        HP_INFO("#%lu  bci=%d  install=%s", (unsigned long)n, entry_bci,
                install_code ? "yes" : "no");
    }

    g_orig(self, env, target, entry_bci, install_code, directive);
}

// ── agent ─────────────────────────────────────────────────────────────────

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_ctx.shutdown();
    HP_INFO("jit-logger: %lu compilations observed; patch reverted", (unsigned long)g_count.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("jit-logger: GetEnv failed");
        return JNI_ERR;
    }

    // Resolve ciMethod::print_short_name(outputStream*)
    g_print_short_name = (print_short_name_fn_t)hp::find_fn_by_demangled(
        HP_FN_ARGS(ciMethod, print_short_name, outputStream*));

    // tty is a global variable in libjvm: outputStream* tty.  Probe the old
    // internal-linkage spellings first, then the exported global (SapMachine
    // 25: `outputStream* tty` lives at `_tty`, the hp::syms::tty probe).
    void** tty_ptr = (void**)hp::find_symbol_quiet("libjvm", tty_static_elf);
    if (!tty_ptr) tty_ptr = (void**)hp::find_symbol_quiet("libjvm", tty_static_macho);
    if (!tty_ptr) tty_ptr = (void**)hp::find_symbol_quiet("libjvm", hp::syms::tty);
    if (tty_ptr) g_tty = *tty_ptr;

    if (!g_print_short_name || !g_tty) {
        HP_ERR("jit-logger: could not resolve print_short_name or tty — will log without names");
        g_print_short_name = nullptr;
    }

    int slot = hp::find_vtable_slot(C2COMPILER_COMPILE_METHOD);
    if (slot < 0) {
        HP_ERR("jit-logger: slot resolution failed");
        return JNI_ERR;
    }
    auto& p = g_ctx.patch_vtable<compile_method_fn_t>(C2COMPILER_COMPILE_METHOD,
                                                      replacement_compile_method);
    if (!g_ctx.ok()) {
        HP_ERR("jit-logger: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "jit-logger", cbs, {JVMTI_EVENT_VM_DEATH})) return JNI_ERR;

    HP_INFO("jit-logger: C2Compiler::compile_method patched at slot %d", slot);
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
