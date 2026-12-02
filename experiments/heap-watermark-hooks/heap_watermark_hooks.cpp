/*
 * heap-watermark-hooks — vtable hack + JNI callback bridge
 *
 * Fires user-registered Java callbacks when heap usage exceeds per-hook
 * watermarks after a GC.  Each hook independently configures:
 *   • threshold   — the heap-usage fraction that triggers it
 *   • fullGcFirst — whether to run a full GC and re-check before calling back
 *   • cooldown    — minimum seconds between consecutive firings
 *
 * Hook: VM_GC_Operation::doit_epilogue() — fires on the VMThread after every GC;
 *       heap state is stable and the Heap_lock is still held.  The VMThread
 *       hook does NO Java work (AGENTS.md rule 8): it only reads the heap
 *       usage and publishes a snapshot into a pre-allocated single-slot
 *       mailbox, then signals a dedicated worker thread with
 *       pthread_cond_signal (same pattern as jfr-gz-writer).  Running Java
 *       callbacks on the VMThread at a safepoint SIGILL-crashes the JVM as
 *       soon as a callback allocates (round-6 Toxic2 probe, exit 132, no
 *       hs_err) and any blocking callback would freeze every Java thread.
 *
 * Worker thread (spawned at VMInit, attached via AttachCurrentThreadAsDaemon):
 * drains the mailbox, calls HeapWatermark.checkWatermarks/wantsFullGc/fire,
 * and performs the fullGcFirst pre-GC via JVM_GC — all from a normal attached
 * Java thread, where allocation and GC scheduling are safe.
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
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <dlfcn.h>
#include <pthread.h>
#include <atomic>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cerrno>
#include <ctime>
#include <string>
#include <unistd.h>

// ── heap vtable helpers ──────────────────────────────────────────────────────
using heap_size_fn_t = size_t (*)(const void* heap);

// CollectedHeap::used()/capacity() are pure virtual (no out-of-line symbol), so
// resolve the slot indices by scanning the concrete G1CollectedHeap vtable —
// override slots keep the same index in every subclass. Never hardcode them.
static int g_slot_used = -1;
static int g_slot_capacity = -1;

// ── VM_GC_Operation object layout ───────────────────────────────────────────
struct VMGCOpView {
    void* vtable;
    void* calling_thread;
    uint32_t gc_count_before;
    uint32_t full_gc_count_before;
    bool full;
    bool prologue_succeeded;
    bool is_shutting_down;
    uint8_t _pad;
    int32_t gc_cause;
};

// ── orig-group identifiers ────────────────────────────────────────────────────
// Each group shares one original doit_epilogue implementation.
//   GC_OP     — VM_GC_Operation::doit_epilogue (G1, Serial, Parallel, base)
//   Z_OP      — VM_ZOperation::doit_epilogue
//   SHENA_BASE — VM_ShenandoahOperation::doit_epilogue
//   SHENA_REF  — VM_ShenandoahReferenceOperation::doit_epilogue
enum OrigGroup { GC_OP = 0, Z_OP = 1, SHENA_BASE = 2, SHENA_REF = 3, N_GROUPS = 4 };

// ── vtable patch targets ──────────────────────────────────────────────────────
// Most VM op classes inherit doit_epilogue from their base (GC_OP, Z_OP,
// SHENA_BASE, SHENA_REF); the plain HP_SLOT entries below are the classes that
// override it themselves.
struct VtableTarget {
    hp::SlotSpec slot;
    OrigGroup group;
};
static constexpr VtableTarget TARGETS[] = {
    // ── G1 ────────────────────────────────────────────────────────────────────
    {HP_SLOT(VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_G1CollectForAllocation, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_G1CollectFull, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_G1TryInitiateConcMark, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_GC_HeapInspection, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT(VM_GC_Sync_Operation, doit_epilogue), GC_OP},
    {HP_SLOT(VM_G1PauseConcurrent, doit_epilogue), GC_OP},
    // ── Serial ────────────────────────────────────────────────────────────────
    {HP_SLOT_INHERITED(VM_SerialCollectForAllocation, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_SerialGCCollect, VM_GC_Operation, doit_epilogue), GC_OP},
    // ── Parallel ─────────────────────────────────────────────────────────────
    {HP_SLOT_INHERITED(VM_ParallelCollectForAllocation, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_ParallelGCCollect, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_CollectForAllocation, VM_GC_Operation, doit_epilogue), GC_OP},
    {HP_SLOT_INHERITED(VM_CollectForMetadataAllocation, VM_GC_Operation, doit_epilogue), GC_OP},
    // ── ZGC ──────────────────────────────────────────────────────────────────
    {HP_SLOT_INHERITED(VM_ZMarkStartYoungAndOld, VM_ZOperation, doit_epilogue), Z_OP},
    {HP_SLOT_INHERITED(VM_ZMarkStartYoung, VM_ZOperation, doit_epilogue), Z_OP},
    {HP_SLOT_INHERITED(VM_ZMarkEndYoung, VM_ZOperation, doit_epilogue), Z_OP},
    {HP_SLOT_INHERITED(VM_ZRelocateStartYoung, VM_ZOperation, doit_epilogue), Z_OP},
    {HP_SLOT_INHERITED(VM_ZMarkEndOld, VM_ZOperation, doit_epilogue), Z_OP},
    {HP_SLOT_INHERITED(VM_ZRelocateStartOld, VM_ZOperation, doit_epilogue), Z_OP},
    // ── Shenandoah (base) ─────────────────────────────────────────────────────
    {HP_SLOT(VM_ShenandoahOperation, doit_epilogue), SHENA_BASE},
    {HP_SLOT_INHERITED(VM_ShenandoahInitMark, VM_ShenandoahOperation, doit_epilogue), SHENA_BASE},
    {HP_SLOT_INHERITED(VM_ShenandoahFinalMarkStartEvac, VM_ShenandoahOperation, doit_epilogue),
     SHENA_BASE},
    {HP_SLOT_INHERITED(VM_ShenandoahInitUpdateRefs, VM_ShenandoahOperation, doit_epilogue),
     SHENA_BASE},
    {HP_SLOT_INHERITED(VM_ShenandoahFinalUpdateRefs, VM_ShenandoahOperation, doit_epilogue),
     SHENA_BASE},
    {HP_SLOT_INHERITED(VM_ShenandoahFinalRoots, VM_ShenandoahOperation, doit_epilogue), SHENA_BASE},
    // ── Shenandoah (reference) ───────────────────────────────────────────────
    {HP_SLOT(VM_ShenandoahReferenceOperation, doit_epilogue), SHENA_REF},
    {HP_SLOT_INHERITED(VM_ShenandoahDegeneratedGC, VM_ShenandoahReferenceOperation, doit_epilogue),
     SHENA_REF},
    {HP_SLOT_INHERITED(VM_ShenandoahFullGC, VM_ShenandoahReferenceOperation, doit_epilogue),
     SHENA_REF},
};
static constexpr int N_TARGETS = (int)(sizeof(TARGETS) / sizeof(TARGETS[0]));

// ── global state ──────────────────────────────────────────────────────────────
using doit_epilogue_fn_t = void (*)(void*);
static hp::VtablePatch<doit_epilogue_fn_t> g_patches[N_TARGETS];
// One original function pointer per orig-group; populated during Agent_OnLoad.
static doit_epilogue_fn_t g_orig[N_GROUPS] = {};
static void** g_heap_ptr = nullptr;
static JavaVM* g_jvm = nullptr;
// Vtable pointer of G1CollectedHeap; set at load time.
// fullGcFirst is only safe under G1 — Serial/Parallel compact synchronously
// and their compactor crashes if JVM_GC is called from inside doit_epilogue
// while the allocating thread is still running.
static void** g_g1_heap_vtable = nullptr;

using system_gc_fn_t = void (*)();
static system_gc_fn_t g_system_gc = nullptr;

// Prevents our fullGcFirst-triggered GC from re-entering the hook logic.
// compare_exchange ensures only one thread ever sets this at a time.
static std::atomic<bool> g_in_full_gc{false};

static std::atomic<uint64_t> g_check_count{0};
static std::atomic<uint64_t> g_fire_count{0};

// ── JNI cache ─────────────────────────────────────────────────────────────────
// Protected by g_jni_mutex during initialisation.
// After g_jni_state reaches READY, fields are read-only (no lock needed).
enum JniState { UNINIT = 0, READY = 1, FAILED = 2 };
static pthread_mutex_t g_jni_mutex = PTHREAD_MUTEX_INITIALIZER;
static std::atomic<int> g_jni_state{UNINIT};
static jclass g_hw_class = nullptr;     // DeleteGlobalRef on unload
static jmethodID g_check_mid = nullptr; // checkWatermarks(D)[I
static jmethodID g_wants_mid = nullptr; // wantsFullGc(I)Z
static jmethodID g_fire_mid = nullptr;  // fire(IDJJ)V

// ── heap reading ──────────────────────────────────────────────────────────────
static bool read_heap_usage(double* pct, size_t* used, size_t* cap) {
    if (!g_heap_ptr) return false;
    if (g_slot_used < 0 || g_slot_capacity < 0) return false; // slots not resolved
    void* heap = *g_heap_ptr;
    if (!heap) return false;
    void** vptr = *(void***)heap;
    if (!vptr) return false;
    size_t u = ((heap_size_fn_t)vptr[g_slot_used])(heap);
    size_t c = ((heap_size_fn_t)vptr[g_slot_capacity])(heap);
    if (c == 0) return false;
    *used = u;
    *cap = c;
    *pct = 100.0 * u / c;
    return true;
}

// ── JNI initialisation (called once, under g_jni_mutex) ─────────────────────
static bool init_jni_locked(JNIEnv* env) {
    jclass cls = env->FindClass("me/bechberger/agent/HeapWatermark");
    if (!cls || env->ExceptionCheck()) {
        env->ExceptionClear();
        HP_ERR("heap-watermark-hooks: HeapWatermark class not found — is the api jar on the boot "
               "classpath?");
        return false;
    }

    jclass ref = (jclass)env->NewGlobalRef(cls);
    env->DeleteLocalRef(cls);
    if (!ref) {
        HP_ERR("heap-watermark-hooks: NewGlobalRef for HeapWatermark failed (OOM?)");
        return false;
    }

    jmethodID chk = env->GetStaticMethodID(ref, "checkWatermarks", "(D)[I");
    jmethodID want = env->GetStaticMethodID(ref, "wantsFullGc", "(I)Z");
    jmethodID fire = env->GetStaticMethodID(ref, "fire", "(IDJJ)V");

    if (!chk || !want || !fire || env->ExceptionCheck()) {
        env->ExceptionClear();
        HP_ERR("heap-watermark-hooks: could not resolve HeapWatermark methods");
        env->DeleteGlobalRef(ref);
        return false;
    }

    g_hw_class = ref;
    g_check_mid = chk;
    g_wants_mid = want;
    g_fire_mid = fire;
    HP_INFO("heap-watermark-hooks: JNI bridge to HeapWatermark ready");
    return true;
}

// Returns true if JNI is ready to use, false if it failed or isn't up yet.
// Performs init at most once; subsequent calls are lock-free on the fast path.
static bool ensure_jni(JNIEnv* env) {
    int state = g_jni_state.load(std::memory_order_acquire);
    if (state == READY) return true;
    if (state == FAILED) return false;

    // Slow path: first caller races to initialise
    pthread_mutex_lock(&g_jni_mutex);
    state = g_jni_state.load(std::memory_order_relaxed);
    if (state == UNINIT) {
        bool ok = init_jni_locked(env);
        g_jni_state.store(ok ? READY : FAILED, std::memory_order_release);
        state = ok ? READY : FAILED;
    }
    pthread_mutex_unlock(&g_jni_mutex);
    return state == READY;
}

// ── RAII helper for JNI int arrays ───────────────────────────────────────────
struct JIntArrayGuard {
    JNIEnv* env;
    jintArray arr;
    jint* elems;
    JIntArrayGuard(JNIEnv* e, jintArray a)
        : env(e), arr(a), elems(a ? e->GetIntArrayElements(a, nullptr) : nullptr) {}
    // The agent worker thread never returns to Java, so its JNI local refs
    // live until thread detach: without DeleteLocalRef every processed GC
    // snapshot pins one int[] forever (observed: +1 [I per paced full GC).
    ~JIntArrayGuard() {
        if (elems) env->ReleaseIntArrayElements(arr, elems, JNI_ABORT);
        if (arr) env->DeleteLocalRef(arr);
    }
    jint len() const { return arr ? env->GetArrayLength(arr) : 0; }
    jint operator[](int i) const { return elems[i]; }
    bool valid() const { return elems != nullptr; }
};

// ── async dispatch mailbox (AGENTS.md rule 8: no Java/JNI on the VMThread) ────
// Publish protocol: VMThread bumps seq to odd, writes the payload fields with
// plain stores, bumps seq to even (release).  The reader spins on odd seq and
// re-verifies after the read — torn reads are impossible in practice (a single
// writer, nanoseconds between the two bumps) and would just coalesce.
static std::atomic<uint64_t> g_snap_seq{0};
static double g_snap_pct = 0.0;
static size_t g_snap_used = 0;
static size_t g_snap_cap = 0;
static bool g_snap_full = false;
static pthread_mutex_t g_snap_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_snap_cond = PTHREAD_COND_INITIALIZER;
static pthread_t g_worker_thread{};
static std::atomic<bool> g_worker_started{false};
static std::atomic<bool> g_dispatch_shutdown{false};

// Worker-exit rendezvous: worker_main posts it after DetachCurrentThread.
// do_cleanup waits BOUNDED (never pthread_join without a timeout): during VM
// teardown the worker can be parked inside a contended Java monitor held by a
// frozen daemon thread, or inside a JVM_GC that never completes (observed:
// ZGC leg of a churn storm hung the whole JVM in VMDeath at 500 % CPU for
// hours — VMDeath callback blocked in pthread_join while the worker sat in
// ObjectMonitor::enter_internal). An unbounded join hangs the JVM shutdown
// forever; abandoning a stuck worker is safe because the process is exiting.
static pthread_mutex_t g_done_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done_cond = PTHREAD_COND_INITIALIZER;
static std::atomic<bool> g_worker_done{false};

// Runs on the VMThread inside doit_epilogue — atomics + condvar signal only.
static void post_gc_snapshot(double pct, size_t used, size_t cap, bool full) {
    g_snap_seq.fetch_add(1, std::memory_order_acq_rel); // → odd: writer active
    g_snap_pct = pct;
    g_snap_used = used;
    g_snap_cap = cap;
    g_snap_full = full;
    g_snap_seq.fetch_add(1, std::memory_order_release); // → even: payload stable
    pthread_mutex_lock(&g_snap_mutex);
    pthread_cond_signal(&g_snap_cond);
    pthread_mutex_unlock(&g_snap_mutex);
}

// ── per-group replacement trampolines ────────────────────────────────────────
// Each trampoline calls the correct original for its group then posts a
// snapshot; NO Java/JNI work happens here (VMThread at a safepoint).

static void do_hook_logic(void* self); // forward

static void repl_gc_op(void* self) {
    g_orig[GC_OP](self);
    do_hook_logic(self);
}
static void repl_z_op(void* self) {
    g_orig[Z_OP](self);
    do_hook_logic(self);
}
static void repl_shena_base(void* self) {
    g_orig[SHENA_BASE](self);
    do_hook_logic(self);
}
static void repl_shena_ref(void* self) {
    g_orig[SHENA_REF](self);
    do_hook_logic(self);
}

static doit_epilogue_fn_t const REPLACEMENTS[N_GROUPS] = {
    repl_gc_op,
    repl_z_op,
    repl_shena_base,
    repl_shena_ref,
};

// ── VMThread-side logic (called by every trampoline) ─────────────────────────
// Runs at a safepoint on the VMThread: reads heap usage and posts a mailbox
// snapshot.  No JNI, no allocation, no JVMTI — AGENTS.md rule 8.
static void do_hook_logic(void* self) {

    // Skip if we triggered this GC ourselves (fullGcFirst path)
    if (g_in_full_gc.load(std::memory_order_acquire)) return;
    if (g_dispatch_shutdown.load(std::memory_order_relaxed)) return;

    g_check_count.fetch_add(1, std::memory_order_relaxed);

    double pct;
    size_t used, cap;
    if (!read_heap_usage(&pct, &used, &cap)) return;

    const VMGCOpView* op = (const VMGCOpView*)self;
    HP_DBG("heap-watermark-hooks: post-GC %.1f%% used (%zu/%zu MB)%s", pct, used >> 20, cap >> 20,
           op->full ? " [full GC]" : "");

    post_gc_snapshot(pct, used, cap, op->full);
}

// ── worker-side dispatch (dedicated attached Java thread) ────────────────────
// All JNI upcalls happen here — safe to allocate Java objects, call JVM_GC,
// and run arbitrary user callbacks.
static void dispatch_snapshot(JNIEnv* env, double pct, size_t used, size_t cap, bool gc_was_full) {
    if (!ensure_jni(env)) return;

    // Ask Java which hook IDs are above threshold and past their cooldown
    jintArray triggered_arr =
        (jintArray)env->CallStaticObjectMethod(g_hw_class, g_check_mid, (jdouble)pct);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return;
    }
    JIntArrayGuard triggered(env, triggered_arr);
    if (!triggered.valid() || triggered.len() == 0) return;

    for (jint i = 0; i < triggered.len(); i++) {
        jint hook_id = triggered[i];

        double fire_pct = pct;
        size_t fire_used = used;
        size_t fire_cap = cap;

        // fullGcFirst: trigger a full GC, then re-check.
        // Only if heap is not dangerously full (>= 92%) — at that point a
        // second GC is unlikely to free enough to matter and risks OOM-crash.
        bool wants_full = env->CallStaticBooleanMethod(g_hw_class, g_wants_mid, hook_id);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            wants_full = false;
        }

        if (wants_full && !gc_was_full && g_system_gc && fire_pct < 92.0) {
            // fullGcFirst stays G1-only by design: Serial/Parallel compact the
            // heap so aggressively that the post-GC re-check would almost
            // always drop below the threshold, which would silently change the
            // documented fire semantics of the original agent under those
            // collectors. Detect active GC via heap vptr.
            void* heap = g_heap_ptr ? *g_heap_ptr : nullptr;
            void** heap_vptr = heap ? *(void***)heap : nullptr;
            bool is_g1 = g_g1_heap_vtable && heap_vptr == g_g1_heap_vtable;
            if (!is_g1) {
                HP_DBG("heap-watermark-hooks: hook %d: fullGcFirst skipped — not G1", (int)hook_id);
                goto fire_hook;
            }
            HP_INFO("heap-watermark-hooks: hook %d: full GC before fire (%.1f%% used)",
                    (int)hook_id, fire_pct);

            bool expected = false;
            bool did_gc =
                g_in_full_gc.compare_exchange_strong(expected, true, std::memory_order_seq_cst);
            if (did_gc) {
                g_system_gc();
                g_in_full_gc.store(false, std::memory_order_seq_cst);
            } else {
                HP_DBG("heap-watermark-hooks: hook %d: full GC already in progress, skipping",
                       (int)hook_id);
            }

            if (did_gc) {
                double pct2;
                size_t u2, c2;
                if (!read_heap_usage(&pct2, &u2, &c2)) continue;
                HP_INFO("heap-watermark-hooks: hook %d: after full GC %.1f%% used", (int)hook_id,
                        pct2);

                jintArray re_arr =
                    (jintArray)env->CallStaticObjectMethod(g_hw_class, g_check_mid, (jdouble)pct2);
                if (env->ExceptionCheck()) {
                    env->ExceptionClear();
                    continue;
                }
                JIntArrayGuard re(env, re_arr);
                bool still = false;
                for (jint j = 0; j < re.len(); j++) {
                    if (re[j] == hook_id) {
                        still = true;
                        break;
                    }
                }
                if (!still) {
                    HP_INFO("heap-watermark-hooks: hook %d: back below threshold after full GC — "
                            "skipped",
                            (int)hook_id);
                    continue;
                }
                fire_pct = pct2;
                fire_used = u2;
                fire_cap = c2;
            }
        }
    fire_hook:
        HP_INFO("heap-watermark-hooks: firing hook %d at %.1f%% used (%zu/%zu MB)", (int)hook_id,
                fire_pct, fire_used >> 20, fire_cap >> 20);
        g_fire_count.fetch_add(1, std::memory_order_relaxed);
        env->CallStaticVoidMethod(g_hw_class, g_fire_mid, hook_id, (jdouble)fire_pct,
                                  (jlong)fire_used, (jlong)fire_cap);
        if (env->ExceptionCheck()) {
            HP_ERR("heap-watermark-hooks: hook %d threw — exception cleared", (int)hook_id);
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
    }
}

// ── worker thread: drains the GC-snapshot mailbox and fires hooks ─────────────
static void* worker_main(void* /*arg*/) {
    JNIEnv* env = nullptr;
    if (g_jvm->AttachCurrentThreadAsDaemon((void**)&env, nullptr) != JNI_OK || !env) {
        HP_ERR("heap-watermark-hooks: worker thread could not attach — hooks disabled");
        return nullptr;
    }

    uint64_t seen = g_snap_seq.load(std::memory_order_acquire); // ignore pre-start backlog
    while (!g_dispatch_shutdown.load(std::memory_order_acquire)) {
        pthread_mutex_lock(&g_snap_mutex);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 100 * 1000 * 1000; // 100 ms poll so shutdown/late signals aren't missed
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&g_snap_cond, &g_snap_mutex, &ts);
        pthread_mutex_unlock(&g_snap_mutex);

        if (g_dispatch_shutdown.load(std::memory_order_acquire)) break;

        // Read the latest snapshot (seal the payload against torn reads)
        uint64_t s;
        double pct;
        size_t used, cap;
        bool full;
        do {
            s = g_snap_seq.load(std::memory_order_acquire);
        } while (s & 1); // writer mid-publish: spin a few ns
        pct = g_snap_pct;
        used = g_snap_used;
        cap = g_snap_cap;
        full = g_snap_full;
        uint64_t s2 = g_snap_seq.load(std::memory_order_acquire);
        if (s != s2) continue; // torn read — a newer snapshot is on the way anyway
        if (s == seen || s == 0) continue;
        seen = s;

        dispatch_snapshot(env, pct, used, cap, full);
    }

    g_jvm->DetachCurrentThread();

    pthread_mutex_lock(&g_done_mutex);
    g_worker_done.store(true, std::memory_order_release);
    pthread_cond_signal(&g_done_cond);
    pthread_mutex_unlock(&g_done_mutex);
    return nullptr;
}

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    bool expected = false;
    if (!g_worker_started.compare_exchange_strong(expected, true)) return;
    if (pthread_create(&g_worker_thread, nullptr, worker_main, nullptr) != 0) {
        g_worker_started.store(false);
        HP_ERR("heap-watermark-hooks: failed to start worker thread — hooks disabled");
    }
}

// ── bootstrap jar helper ──────────────────────────────────────────────────────
static std::string agent_dir() {
    Dl_info info;
    if (dladdr((void*)(uintptr_t)Agent_OnLoad, &info) && info.dli_fname) {
        std::string p(info.dli_fname);
        auto s = p.rfind('/');
        if (s != std::string::npos) return p.substr(0, s);
    }
    return ".";
}

// ── shutdown: VMDeath and Agent_OnUnload share one cleanup path ───────────────
static std::atomic<bool> g_hw_cleaned_up{false};

static void do_cleanup(JNIEnv* env) {
    bool expected = false;
    if (!g_hw_cleaned_up.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;

    // 1. Stop the mail flow, then wait BOUNDED for the worker to exit (see
    //    the g_done_* declaration comment): if the worker is stuck in a Java
    //    monitor or JVM_GC during teardown, we abandon it — it detaches as a
    //    daemon and dies with the process. An unbounded pthread_join here hung
    //    JVM shutdown under ZGC churn (repro: ZGC leg of HwChurnT1).
    g_dispatch_shutdown.store(true, std::memory_order_release);
    pthread_mutex_lock(&g_snap_mutex);
    pthread_cond_signal(&g_snap_cond);
    pthread_mutex_unlock(&g_snap_mutex);
    bool worker_done = false;
    if (g_worker_started.load(std::memory_order_acquire)) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 3;
        pthread_mutex_lock(&g_done_mutex);
        while (!g_worker_done.load(std::memory_order_acquire)) {
            if (pthread_cond_timedwait(&g_done_cond, &g_done_mutex, &ts) == ETIMEDOUT) break;
        }
        worker_done = g_worker_done.load(std::memory_order_acquire);
        pthread_mutex_unlock(&g_done_mutex);
        if (worker_done)
            pthread_join(g_worker_thread, nullptr);
        else
            HP_ERR("heap-watermark-hooks: worker thread did not exit in 3 s during cleanup — "
                   "abandoning it (safe: process is exiting)");
    }

    // 2. Revert every doit_epilogue patch.
    for (int i = 0; i < N_TARGETS; i++)
        g_patches[i].revert();

    // Clean up the global class reference — only if the worker is gone for
    // sure; a stuck worker may still be holding it across a JNI upcall.
    if (g_hw_class && worker_done) {
        if (!env && g_jvm) g_jvm->GetEnv((void**)&env, JNI_VERSION_1_8);
        if (env) env->DeleteGlobalRef(g_hw_class);
        g_hw_class = nullptr;
    }

    HP_INFO("heap-watermark-hooks: %lu GC checks, %lu hook firings; patches reverted",
            (unsigned long)g_check_count.load(), (unsigned long)g_fire_count.load());
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv* env) {
    do_cleanup(env);
}

// ── agent entry points ────────────────────────────────────────────────────────
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    g_jvm = vm;

    // Add API jar to bootstrap class loader before any Java code runs
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) == JNI_OK && jvmti) {
        std::string jar = agent_dir() + "/heap-watermark-hooks-api.jar";
        jvmtiError err = jvmti->AddToBootstrapClassLoaderSearch(jar.c_str());
        if (err == JVMTI_ERROR_NONE)
            HP_INFO("heap-watermark-hooks: added %s to bootstrap classpath", jar.c_str());
        else
            HP_ERR("heap-watermark-hooks: AddToBootstrapClassLoaderSearch(%s) failed: %d",
                   jar.c_str(), (int)err);

        // AGENTS.md rule 6: revert all patches on VMDeath (Agent_OnUnload
        // runs the same cleanup path as a fallback).  VMInit spawns the
        // hook-dispatch worker thread.
        jvmtiEventCallbacks cbs{};
        cbs.VMDeath = cb_vm_death;
        cbs.VMInit = cb_vm_init;
        if (!hp::setup_events(jvmti, "heap-watermark-hooks", cbs,
                              {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_VM_INIT}))
            return 1;
    }

    g_heap_ptr = (void**)hp::find_symbol("libjvm", hp::syms::universe_collected_heap);
    if (!g_heap_ptr) {
        HP_ERR("heap-watermark-hooks: Universe::_collectedHeap not found");
        return 1;
    }

    // Zero-arg `const` virtuals, single overload — const anchor pins them.
    g_slot_used = hp::find_vtable_slot(HP_SLOT_ARGS(G1CollectedHeap, used, const));
    g_slot_capacity = hp::find_vtable_slot(HP_SLOT_ARGS(G1CollectedHeap, capacity, const));
    if (g_slot_used < 0 || g_slot_capacity < 0) {
        HP_ERR("heap-watermark-hooks: could not resolve used()/capacity() vtable slots — "
               "watermark checks disabled");
        return 1;
    }

    g_system_gc = (system_gc_fn_t)hp::find_symbol_quiet("libjvm", hp::syms::jvm_gc_macho);
    if (!g_system_gc)
        g_system_gc = (system_gc_fn_t)hp::find_symbol_quiet("libjvm", hp::syms::jvm_gc);
    if (!g_system_gc)
        HP_INFO(
            "heap-watermark-hooks: JVM_GC not found — fullGcFirst hooks will fire without pre-GC");

    int applied = 0;
    for (int i = 0; i < N_TARGETS; i++) {
        OrigGroup grp = TARGETS[i].group;
        if (g_patches[i]._init(TARGETS[i].slot, REPLACEMENTS[grp])) {
            if (!g_orig[grp]) g_orig[grp] = g_patches[i].orig;
            applied++;
        }
    }
    if (applied == 0) {
        HP_ERR("heap-watermark-hooks: no vtable patches succeeded — aborting");
        return 1;
    }

    // Resolve G1CollectedHeap vtable for runtime GC detection (fullGcFirst safety check)
    void* g1_vtv = hp::find_symbol("libjvm", hp::syms::g1_collected_heap_vtable);
    if (g1_vtv) g_g1_heap_vtable = (void**)((uintptr_t)g1_vtv + 16); // skip offset-to-top + RTTI

    HP_INFO("heap-watermark-hooks: patched %d/%d vtables; fullGcFirst %s", applied, N_TARGETS,
            g_g1_heap_vtable ? "enabled (G1 detected)" : "disabled (G1 vtable not found)");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    do_cleanup(nullptr);
}
