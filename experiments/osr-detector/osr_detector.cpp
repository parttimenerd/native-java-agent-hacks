/*
 * osr-detector — finds on-stack-replacement (OSR) compilations.
 *
 * Patches the compile_method vtable slot of BOTH the C1 compiler (Compiler)
 * and the C2 compiler (C2Compiler) and inspects the entry BCI: a non-negative
 * bci means this is an OSR compile — the JVM is replacing a frame that is
 * already running inside a hot loop, because the method never returned to a
 * normal call site.  OSR compilations are the signature of a long-running loop
 * (batch jobs, tight numeric kernels); a flood of them can indicate a
 * pathological loop that will never get a normal (cheaper) compilation.
 *
 * Counts OSR vs normal compiles, records the OSR entry bci + method name of
 * each OSR compile, and prints a summary at VMDeath.
 *
 * Method names are captured at record time by directing
 * ciMethod::print_short_name at a stringStream built over a stack buffer, so
 * the report holds plain C strings.  compile_method runs on the CompilerThread
 * in a normal (non-safepoint) state — rule-8-safe.  A mutex serializes records.
 *
 * Options: quiet | verbose (verbose live-logs each OSR compile).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux.
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <jvmti.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <pthread.h>

// stringStream::stringStream(char* buf, size_t size) — placement ctor over a
// caller buffer; renders a method name into a plain C string.
HP_MANGLE(stringstream_ctor, "__ZN12stringStreamC2EPcm");

struct ciEnv;
struct ciMethod;
struct DirectiveSet;

using compile_method_fn_t = void (*)(void*, ciEnv*, ciMethod*, int, bool, DirectiveSet*);
using print_short_name_fn_t = void (*)(ciMethod*, void* stream);
using stringstream_ctor_fn_t = void (*)(void* self, char* buf, size_t size);

// ── OSR record table ─────────────────────────────────────────────────────────
static constexpr int kMaxOsr = 64; // further OSR compiles are counted, not listed
struct OsrEntry {
    int bci;
    char tier;
    char name[160];
};
static OsrEntry g_osr[kMaxOsr];
static int g_osr_n = 0;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static std::atomic<uint64_t> g_osr_count{0};
static std::atomic<uint64_t> g_normal_count{0};

static hp::AgentContext g_ctx("osr-detector");
static compile_method_fn_t g_orig_c1 = nullptr;
static compile_method_fn_t g_orig_c2 = nullptr;
static print_short_name_fn_t g_print_short_name = nullptr;
static stringstream_ctor_fn_t g_ss_ctor = nullptr;

static void render_name(ciMethod* m, char* out, size_t cap) {
    out[0] = '\0';
    if (!g_print_short_name || !g_ss_ctor || !m) {
        snprintf(out, cap, "<unknown>");
        return;
    }
    alignas(16) unsigned char objmem[1024];
    char buf[256];
    buf[0] = '\0';
    g_ss_ctor(objmem, buf, sizeof(buf));
    g_print_short_name(m, objmem);
    const char* s = buf;
    while (*s == ' ')
        s++;
    snprintf(out, cap, "%s", s);
}

static void record_osr(int bci, char tier, ciMethod* m) {
    pthread_mutex_lock(&g_lock);
    if (g_osr_n < kMaxOsr) {
        g_osr[g_osr_n].bci = bci;
        g_osr[g_osr_n].tier = tier;
        render_name(m, g_osr[g_osr_n].name, sizeof(g_osr[g_osr_n].name));
        g_osr_n++;
    }
    pthread_mutex_unlock(&g_lock);
}

static void body(void* self, ciEnv* env, ciMethod* target, int bci, bool install, DirectiveSet* dir,
                 compile_method_fn_t orig, char tier) {
    bool is_osr = (bci >= 0);
    if (is_osr) {
        uint64_t n = g_osr_count.fetch_add(1, std::memory_order_relaxed) + 1;
        if (hp::g_log_level >= 2) {
            char nm[160];
            render_name(target, nm, sizeof(nm));
            HP_INFO("osr-detector: live OSR #%llu bci=%d C%c %s", (unsigned long long)n, bci, tier,
                    nm);
        }
        record_osr(bci, tier, target);
    } else {
        g_normal_count.fetch_add(1, std::memory_order_relaxed);
    }
    orig(self, env, target, bci, install, dir);
}

static void hook_c1(void* s, ciEnv* e, ciMethod* m, int b, bool i, DirectiveSet* d) {
    body(s, e, m, b, i, d, g_orig_c1, '1');
}
static void hook_c2(void* s, ciEnv* e, ciMethod* m, int b, bool i, DirectiveSet* d) {
    body(s, e, m, b, i, d, g_orig_c2, '2');
}

static void print_report() {
    uint64_t osr = g_osr_count.load();
    uint64_t norm = g_normal_count.load();
    fprintf(stderr, "[osr-detector] %llu OSR compilations, %llu normal compilations\n",
            (unsigned long long)osr, (unsigned long long)norm);
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_osr_n; i++)
        fprintf(stderr, "[osr-detector]   OSR bci=%d  C%c  %s\n", g_osr[i].bci, g_osr[i].tier,
                g_osr[i].name);
    pthread_mutex_unlock(&g_lock);
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    if (g_cleaned.exchange(true)) return;
    print_report();
    g_ctx.shutdown();
    HP_INFO("osr-detector: patches reverted");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("osr-detector: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    g_print_short_name = (print_short_name_fn_t)hp::find_fn_by_demangled(
        HP_FN_ARGS(ciMethod, print_short_name, outputStream*));
    g_ss_ctor = (stringstream_ctor_fn_t)hp::find_symbol_quiet("libjvm", stringstream_ctor);
    if (!g_print_short_name || !g_ss_ctor)
        HP_ERR("osr-detector: name rendering unavailable — names will show as <unknown>");

    int patched = 0;
    {
        auto& p = g_ctx.patch_vtable<compile_method_fn_t>(OSR_C1_COMPILE_METHOD, hook_c1);
        if (g_ctx.ok()) {
            g_orig_c1 = p.orig;
            patched++;
            HP_INFO("osr-detector: patched Compiler::compile_method (C1)");
        } else
            HP_ERR("osr-detector: Compiler::compile_method (C1) patch failed");
    }
    {
        auto& p = g_ctx.patch_vtable<compile_method_fn_t>(OSR_C2_COMPILE_METHOD, hook_c2);
        if (g_ctx.ok()) {
            g_orig_c2 = p.orig;
            patched++;
            HP_INFO("osr-detector: patched C2Compiler::compile_method (C2)");
        } else
            HP_ERR("osr-detector: C2Compiler::compile_method (C2) patch failed");
    }
    if (patched == 0) {
        HP_ERR("osr-detector: no compiler vtable patched — agent inert");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "osr-detector", cbs, {JVMTI_EVENT_VM_DEATH})) return JNI_ERR;
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
