/*
 * heap-watermark-hooks — vtable hack + JNI callback bridge
 *
 * Fires user-registered Java callbacks when heap usage exceeds per-hook
 * watermarks after a GC.  Each hook independently configures:
 *   • threshold   — the heap-usage fraction that triggers it
 *   • fullGcFirst — whether to run a full GC and re-check before calling back
 *   • cooldown    — minimum seconds between consecutive firings
 *
 * Hook: VM_GC_Operation::doit_epilogue() — same as heap-watermark-cmd.
 *
 * Java API (me.bechberger.agent.HeapWatermark):
 *   HeapWatermark.onHeapAbove(0.8).run(() -> cache.clear());
 *   HeapWatermark.onHeapAbove(0.9).doFullGcFirst().cooldown(30)
 *       .call((pct, used, cap) -> log("heap " + pct + "% used"));
 *
 * The agent auto-appends heap-watermark-hooks-api.jar to the boot class path
 * so HeapWatermark is always accessible regardless of application class loader.
 *
 * Category: 🛠 Useful
 */

#include "../../hotpatch/hotpatch.h"

#include <jvmti.h>
#include <jni.h>
#include <dlfcn.h>
#include <atomic>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <time.h>
#include <unistd.h>

// ── heap size function type ──────────────────────────────────────────────────
using heap_size_fn_t = size_t (*)(const void* heap);

// ── CollectedHeap vtable slot indices (SapMachine 25 aarch64) ───────────────
static const int SLOT_USED     = 12;
static const int SLOT_CAPACITY = 11;

// ── VM_GC_Operation object layout ───────────────────────────────────────────
struct VMGCOpView {
    void*    vtable;
    void*    calling_thread;
    uint32_t gc_count_before;
    uint32_t full_gc_count_before;
    bool     full;
    bool     prologue_succeeded;
    bool     is_shutting_down;
    uint8_t  _pad;
    int32_t  gc_cause;
};

// ── vtable patch targets (same set as heap-watermark-cmd) ────────────────────
struct VtableTarget { const char* sym; int slot; };
static constexpr VtableTarget TARGETS[] = {
    { "__ZTV15VM_GC_Operation",               2 },
    { "__ZTV25VM_G1CollectForAllocation",      2 },
    { "__ZTV16VM_G1CollectFull",               2 },
    { "__ZTV24VM_G1TryInitiateConcMark",       2 },
    { "__ZTV20VM_GC_HeapInspection",           2 },
    { "__ZTV20VM_GC_Sync_Operation",           2 },
    { "__ZTV20VM_G1PauseConcurrent",          15 },
};
static constexpr int N_TARGETS = (int)(sizeof(TARGETS)/sizeof(TARGETS[0]));

// ── globals ──────────────────────────────────────────────────────────────────
static hp::VtablePatch       g_patches[N_TARGETS];
static void (*g_orig)(void*) = nullptr;
static void**                g_heap_ptr       = nullptr;
static JavaVM*               g_jvm            = nullptr;

using system_gc_fn_t = void (*)();
static system_gc_fn_t        g_system_gc      = nullptr;
static std::atomic<bool>     g_in_full_gc{false};
static std::atomic<uint64_t> g_check_count{0};
static std::atomic<uint64_t> g_fire_count{0};

// ── JNI cache — initialised lazily on first GC ──────────────────────────────
static std::atomic<bool>     g_jni_ready{false};
static jclass                g_hw_class       = nullptr;  // global ref
static jmethodID             g_check_mid      = nullptr;  // checkWatermarks(D)[I
static jmethodID             g_wants_gc_mid   = nullptr;  // wantsFullGc(I)Z
static jmethodID             g_fire_mid       = nullptr;  // fire(IDJJ)V

// ── heap reading ─────────────────────────────────────────────────────────────
static size_t call_heap_slot(void* heap, int slot) {
    void** vptr = *(void***)heap;
    return ((heap_size_fn_t)vptr[slot])(heap);
}

static bool read_heap_usage(double* pct_out, size_t* used_out, size_t* cap_out) {
    if (!g_heap_ptr) return false;
    void* heap = *g_heap_ptr;
    if (!heap) return false;
    size_t used = call_heap_slot(heap, SLOT_USED);
    size_t cap  = call_heap_slot(heap, SLOT_CAPACITY);
    if (cap == 0) return false;
    *used_out = used;
    *cap_out  = cap;
    *pct_out  = 100.0 * used / cap;
    return true;
}

// ── lazy JNI initialisation ──────────────────────────────────────────────────
static bool init_jni(JNIEnv* env) {
    jclass cls = env->FindClass("me/bechberger/agent/HeapWatermark");
    if (!cls) {
        env->ExceptionClear();
        HP_ERR("heap-watermark-hooks: HeapWatermark class not found — is the api jar on the boot classpath?");
        return false;
    }
    g_hw_class     = (jclass)env->NewGlobalRef(cls);
    g_check_mid    = env->GetStaticMethodID(g_hw_class, "checkWatermarks", "(D)[I");
    g_wants_gc_mid = env->GetStaticMethodID(g_hw_class, "wantsFullGc",     "(I)Z");
    g_fire_mid     = env->GetStaticMethodID(g_hw_class, "fire",            "(IDJJ)V");
    if (!g_check_mid || !g_wants_gc_mid || !g_fire_mid) {
        HP_ERR("heap-watermark-hooks: could not resolve HeapWatermark methods");
        return false;
    }
    HP_INFO("heap-watermark-hooks: JNI bridge to HeapWatermark initialised");
    g_jni_ready.store(true, std::memory_order_release);
    return true;
}

// ── replacement doit_epilogue ─────────────────────────────────────────────────
static void replacement_doit_epilogue(void* self) {
    g_orig(self);  // always call original first

    if (g_in_full_gc.load(std::memory_order_relaxed)) return;
    g_check_count.fetch_add(1, std::memory_order_relaxed);

    double pct; size_t used, cap;
    if (!read_heap_usage(&pct, &used, &cap)) return;

    const VMGCOpView* op = (const VMGCOpView*)self;

    HP_DBG("heap-watermark-hooks: post-GC check: %.1f%% used (%zu/%zu MB)%s",
           pct, used >> 20, cap >> 20, op->full ? " [full GC]" : "");

    // Lazily attach to JVM and resolve JNI method IDs
    JNIEnv* env = nullptr;
    if (g_jvm->GetEnv((void**)&env, JNI_VERSION_1_8) != JNI_OK) return;

    if (!g_jni_ready.load(std::memory_order_acquire)) {
        if (!init_jni(env)) return;
    }

    // Ask Java which hooks are above threshold
    jintArray triggered = (jintArray)env->CallStaticObjectMethod(
        g_hw_class, g_check_mid, (jdouble)pct);
    if (!triggered || env->ExceptionCheck()) { env->ExceptionClear(); return; }

    jint len = env->GetArrayLength(triggered);
    if (len == 0) return;

    jint* ids = env->GetIntArrayElements(triggered, nullptr);

    for (jint i = 0; i < len; i++) {
        jint idx = ids[i];

        // Snapshot of heap at the point we evaluate this hook
        double fire_pct  = pct;
        size_t fire_used = used;
        size_t fire_cap  = cap;

        // Check if this hook wants a full GC first (and this wasn't already one).
        // Skip if heap is dangerously full (>95%) — triggering another GC there
        // risks a crash inside a running evacuation cycle.
        bool wants_full = env->CallStaticBooleanMethod(g_hw_class, g_wants_gc_mid, idx);
        if (wants_full && !op->full && g_system_gc && fire_pct < 95.0) {
            HP_INFO("heap-watermark-hooks: hook %d wants full GC first (%.1f%% used)", (int)idx, fire_pct);
            g_in_full_gc.store(true, std::memory_order_seq_cst);
            g_system_gc();
            g_in_full_gc.store(false, std::memory_order_seq_cst);

            double pct2; size_t u2, c2;
            if (!read_heap_usage(&pct2, &u2, &c2)) continue;
            HP_INFO("heap-watermark-hooks: hook %d: after full GC %.1f%% used", (int)idx, pct2);

            // Re-check: does this hook's threshold still hold?
            jintArray retriggered = (jintArray)env->CallStaticObjectMethod(
                g_hw_class, g_check_mid, (jdouble)pct2);
            if (!retriggered || env->ExceptionCheck()) { env->ExceptionClear(); continue; }
            jint rlen = env->GetArrayLength(retriggered);
            jint* rids = env->GetIntArrayElements(retriggered, nullptr);
            bool still = false;
            for (jint j = 0; j < rlen; j++) { if (rids[j] == idx) { still = true; break; } }
            env->ReleaseIntArrayElements(retriggered, rids, JNI_ABORT);
            if (!still) {
                HP_INFO("heap-watermark-hooks: hook %d: below threshold after full GC — skipping", (int)idx);
                continue;
            }
            fire_pct  = pct2;
            fire_used = u2;
            fire_cap  = c2;
        }

        HP_INFO("heap-watermark-hooks: firing hook %d at %.1f%% used (%zu/%zu MB)",
                (int)idx, fire_pct, fire_used >> 20, fire_cap >> 20);
        g_fire_count.fetch_add(1, std::memory_order_relaxed);
        env->CallStaticVoidMethod(g_hw_class, g_fire_mid,
                                  idx, (jdouble)fire_pct,
                                  (jlong)fire_used, (jlong)fire_cap);
        if (env->ExceptionCheck()) {
            HP_ERR("heap-watermark-hooks: hook %d threw an exception", (int)idx);
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
    }

    env->ReleaseIntArrayElements(triggered, ids, JNI_ABORT);
}

// ── bootstrap jar path helper ────────────────────────────────────────────────

// Returns the directory containing the currently loaded agent dylib.
static std::string agent_dir() {
    Dl_info info;
    if (dladdr((void*)Agent_OnLoad, &info) && info.dli_fname) {
        std::string path(info.dli_fname);
        auto slash = path.rfind('/');
        if (slash != std::string::npos) return path.substr(0, slash);
    }
    return ".";
}

// ── agent ─────────────────────────────────────────────────────────────────────
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    g_jvm = vm;

    // Add the API jar to the bootstrap class loader so HeapWatermark is always
    // visible even before the application class loader is set up.
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) == JNI_OK && jvmti) {
        std::string jar = agent_dir() + "/heap-watermark-hooks-api.jar";
        jvmtiError err = jvmti->AddToBootstrapClassLoaderSearch(jar.c_str());
        if (err == JVMTI_ERROR_NONE)
            HP_INFO("heap-watermark-hooks: added %s to bootstrap classpath", jar.c_str());
        else
            HP_ERR("heap-watermark-hooks: AddToBootstrapClassLoaderSearch(%s) failed: %d", jar.c_str(), (int)err);
    }

    // Locate Universe::_collectedHeap
    g_heap_ptr = (void**)hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
    if (!g_heap_ptr) {
        HP_ERR("heap-watermark-hooks: could not find Universe::_collectedHeap");
        return 1;
    }

    g_system_gc = (system_gc_fn_t)hp::find_symbol("libjvm", "_JVM_GC");
    if (!g_system_gc)
        g_system_gc = (system_gc_fn_t)hp::find_symbol("libjvm", "JVM_GC");

    // Patch all concrete GC operation vtables
    if (!g_patches[0].apply("libjvm", TARGETS[0].sym, TARGETS[0].slot,
                             (void*)replacement_doit_epilogue)) {
        HP_ERR("heap-watermark-hooks: vtable patch failed");
        return 1;
    }
    g_orig = (void (*)(void*))g_patches[0].orig_fn;

    int applied = 1;
    for (int i = 1; i < N_TARGETS; i++) {
        if (g_patches[i].apply("libjvm", TARGETS[i].sym, TARGETS[i].slot,
                               (void*)replacement_doit_epilogue))
            applied++;
    }
    HP_INFO("heap-watermark-hooks: patched %d vtables; waiting for Java hooks via HeapWatermark.register()", applied);
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    for (int i = 0; i < N_TARGETS; i++) g_patches[i].revert();
    HP_INFO("heap-watermark-hooks: %lu GC checks, %lu hook firings; patches reverted",
            (unsigned long)g_check_count.load(),
            (unsigned long)g_fire_count.load());
}
