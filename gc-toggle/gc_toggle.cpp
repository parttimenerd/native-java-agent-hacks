/*
 * gc_toggle: JVMTI agent that suppresses ALL G1GC pauses and exposes a Java API
 * to enable/disable GC suppression at runtime.
 *
 * GC suppression: patches the doit() virtual method of every G1 VM operation
 * that can trigger a GC cycle. When g_gc_disabled == 1, all GC cycles are dropped.
 *
 * Patched VM operation vtables (all in __DATA_CONST, require vm_protect Mach API):
 *   VM_G1CollectForAllocation::doit() — allocation-pressure young GC
 *   VM_G1CollectFull::doit()          — full compaction (evacuation failure upgrade)
 *   VM_G1TryInitiateConcMark::doit()  — concurrent mark start (triggers young GC)
 *   VM_G1PauseConcurrent::doit()      — concurrent phase pauses
 *   VM_G1PauseRemark::doit()          — remark pause
 *   VM_G1PauseCleanup::doit()         — cleanup pause
 *
 * Also patches G1CollectedHeap vtable (per-instance copy-on-write):
 *   collect(GCCause)         — explicit System.gc() calls
 *   do_full_collection(bool) — explicit full collection
 *
 * The replacement for VM_G1CollectForAllocation::doit() calls
 * G1CollectedHeap::attempt_allocation_at_safepoint(word_size, false) to try to
 * get a free region without running GC. If the heap is exhausted, returns null
 * which becomes OOM on the Java side.
 *
 * Java API (registered via JVMTI ClassPrepare on GcToggle):
 *   static native boolean disable()      — suppress GC; returns previous state
 *   static native boolean enable()       — resume GC; returns previous state
 *   static native boolean isDisabled()   — query suppression state
 *
 * Verified on: SapMachine 25 aarch64 macOS.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>

// vtable for VM_G1PauseRemark (dead-stripped in some JDK builds — quietly probed):
HP_MANGLE(vm_pause_remark_vtable, "__ZTV18VM_G1PauseRemark");
// vtable for VM_G1PauseCleanup (dead-stripped in some JDK builds — quietly probed):
HP_MANGLE(vm_pause_cleanup_vtable, "__ZTV19VM_G1PauseCleanup");
#include <atomic>

// ---------------------------------------------------------------------------
// Global GC-disabled flag (atomic for Java-thread access, read at safepoint)
// ---------------------------------------------------------------------------
static std::atomic<int> g_gc_disabled{0};

// Observability for the demo/tests: how many GC attempts were suppressed vs
// forwarded to the JVM's real implementation.
static std::atomic<long> g_suppressed{0};
static std::atomic<long> g_forwarded{0};

static inline void count_suppressed() {
    g_suppressed.fetch_add(1, std::memory_order_relaxed);
}
static inline void count_forwarded() {
    g_forwarded.fetch_add(1, std::memory_order_relaxed);
}

// Forward declarations for symbols resolved at VMInit
typedef void* (*attempt_at_sp_fn)(void* heap, size_t word_size, bool expect_null);
static attempt_at_sp_fn g_attempt_at_safepoint = nullptr;
static void* g_g1_heap = nullptr;

// ---------------------------------------------------------------------------
// G1CollectedHeap vtable state (per-instance copy-on-write via InstanceVtablePatch)
// ---------------------------------------------------------------------------
static hp::InstanceVtablePatch g_g1_patch;

// Original entries — hooks forward here when GC is enabled.
typedef void (*collect_fn_t)(void* self, int cause);
typedef void (*do_full_collection_fn_t)(void* self, bool clear_all);
static collect_fn_t g_orig_collect = nullptr;
static do_full_collection_fn_t g_orig_do_full_collection = nullptr;

static void replacement_collect(void* self, int cause) {
    if (g_gc_disabled.load(std::memory_order_relaxed)) {
        count_suppressed();
        HP_INFO("collect() suppressed");
        return;
    }
    count_forwarded();
    if (g_orig_collect) g_orig_collect(self, cause);
}

static void replacement_do_full_collection(void* self, bool clear_all) {
    if (g_gc_disabled.load(std::memory_order_relaxed)) {
        count_suppressed();
        HP_INFO("do_full_collection() suppressed");
        return;
    }
    count_forwarded();
    if (g_orig_do_full_collection) g_orig_do_full_collection(self, clear_all);
}

// ---------------------------------------------------------------------------
// VM_G1Collect* vtable state (in-place patch via AgentContext)
// ---------------------------------------------------------------------------
static hp::AgentContext g_ctx("gc-toggle");

typedef void (*doit_fn_t)(void*);

// Every hook gets its own original — one shared hook for several vtables
// cannot know which original to forward to.
static doit_fn_t g_orig_conc_mark_doit = nullptr;
static doit_fn_t g_orig_pause_concurrent_doit = nullptr;
static doit_fn_t g_orig_pause_remark_doit = nullptr;
static doit_fn_t g_orig_pause_cleanup_doit = nullptr;
static doit_fn_t g_orig_collect_full_doit = nullptr;
static doit_fn_t g_orig_collect_for_alloc_doit = nullptr;

#define HP_GC_TOGGLE_OP_HOOK(NAME, ORIG)                                                           \
    static void NAME(void* op) {                                                                   \
        if (g_gc_disabled.load(std::memory_order_relaxed)) {                                       \
            count_suppressed();                                                                    \
            HP_INFO(#NAME " suppressed");                                                          \
            return;                                                                                \
        }                                                                                          \
        count_forwarded();                                                                         \
        if (ORIG) ORIG(op);                                                                        \
    }

HP_GC_TOGGLE_OP_HOOK(replacement_conc_mark_doit, g_orig_conc_mark_doit)
HP_GC_TOGGLE_OP_HOOK(replacement_pause_concurrent_doit, g_orig_pause_concurrent_doit)
HP_GC_TOGGLE_OP_HOOK(replacement_pause_remark_doit, g_orig_pause_remark_doit)
HP_GC_TOGGLE_OP_HOOK(replacement_pause_cleanup_doit, g_orig_pause_cleanup_doit)
HP_GC_TOGGLE_OP_HOOK(replacement_collect_full_doit, g_orig_collect_full_doit)

static void replacement_collect_for_alloc_doit(void* op) {
    if (!g_gc_disabled.load(std::memory_order_relaxed)) {
        count_forwarded();
        if (g_orig_collect_for_alloc_doit) g_orig_collect_for_alloc_doit(op);
        return;
    }
    // VM_CollectForAllocation in SapMachine 25 (gcVMOperations.hpp):
    //   VM_Operation:  vptr@0x00, _calling_thread@0x08
    //   VM_GC_Operation (via VM_GC_Sync_Operation, no fields):
    //     _gc_count_before@0x10, _full_gc_count_before@0x14,
    //     _full@0x18, _prologue_succeeded@0x19, _gc_cause@0x1c
    //   VM_CollectForAllocation: _word_size@0x20, _result@0x28
    // These fields are NOT exported in gHotSpotVMStructs, so runtime discovery
    // is impossible; the header derivation above is validated on first use
    // before the agent ever writes into the op (a layout shift must never turn
    // the _result write below into silent heap corruption).
    static std::atomic<uint8_t> g_layout_state{0}; // 0=unchecked 1=valid 2=bogus
    uint8_t st = g_layout_state.load(std::memory_order_acquire);
    if (st == 0) {
        size_t probe_words = 0;
        void* probe_result = reinterpret_cast<void*>(0x1);
        memcpy(&probe_words, (char*)op + 0x20, sizeof(probe_words));
        memcpy(&probe_result, (char*)op + 0x28, sizeof(probe_result));
        // _result is constructor-initialized to null and _word_size is a byte/
        // word request issued before any GC ran — both must hold at doit time.
        bool sane = probe_result == nullptr && probe_words > 0 && probe_words < (size_t{1} << 33);
        st = sane ? 1 : 2;
        g_layout_state.store(st, std::memory_order_release);
        if (!sane) {
            HP_ERR("VM_CollectForAllocation layout probe failed "
                   "(word_size=%zu result=%p) — allocation suppression disabled",
                   probe_words, probe_result);
        }
    }
    if (st != 1) {
        count_forwarded();
        if (g_orig_collect_for_alloc_doit) g_orig_collect_for_alloc_doit(op);
        return;
    }
    // +0x20 = _word_size (size_t), +0x28 = _result (HeapWord*) — see derivation
    // above; validated once on first use by the probe.
    size_t word_size = 0;
    memcpy(&word_size, (char*)op + 0x20, sizeof(word_size));
    void* result = nullptr;
    if (g_g1_heap && g_attempt_at_safepoint && word_size > 0)
        result = g_attempt_at_safepoint(g_g1_heap, word_size, false);
    if (!result) {
        // The fallback region allocation failed (heap full or symbols
        // unresolved) — the JVM must never starve just because suppression is
        // on, so hand the op to the real collection after all.
        count_forwarded();
        HP_INFO("VM_G1CollectForAllocation::doit() fallback alloc failed "
                "(word_size=%zu) — forwarding to the real GC",
                word_size);
        if (g_orig_collect_for_alloc_doit) g_orig_collect_for_alloc_doit(op);
        return;
    }
    count_suppressed();
    HP_INFO("VM_G1CollectForAllocation::doit() intercepted (word_size=%zu) — "
            "satisfied with region %p, GC skipped",
            word_size, result);
    memcpy((char*)op + 0x28, &result, sizeof(result));
}

// ---------------------------------------------------------------------------
// Patch vtables
// ---------------------------------------------------------------------------
static bool patch_g1_vtable(void* heap_obj) {
    HP_DBG("G1CollectedHeap @ %p  vptr @ %p", heap_obj, *(void***)heap_obj);
    // G1CollectedHeap::collect(GCCause::Cause) — single overload, args verified.
    if (!g_g1_patch.prepare(heap_obj, HP_SLOT_ARGS(G1CollectedHeap, collect, GCCause::Cause)))
        return false;
    int slot_collect = hp::find_vtable_slot(HP_SLOT_ARGS(G1CollectedHeap, collect, GCCause::Cause));
    if (slot_collect < 0) return false;
    g_orig_collect = (collect_fn_t)g_g1_patch.orig_vtable[slot_collect];
    g_g1_patch.patch_slot(slot_collect, (void*)replacement_collect);
    // G1CollectedHeap::do_full_collection(bool) — the only virtual overload
    // (do_full_collection(bool, bool, unsigned long) is not virtual).
    int slot_full = hp::find_vtable_slot(HP_SLOT_ARGS(G1CollectedHeap, do_full_collection, bool));
    if (slot_full < 0) return false;
    g_orig_do_full_collection = (do_full_collection_fn_t)g_g1_patch.orig_vtable[slot_full];
    g_g1_patch.patch_slot(slot_full, (void*)replacement_do_full_collection);
    g_g1_patch.commit(heap_obj);
    HP_INFO("G1CollectedHeap vtable patched");
    return true;
}

static bool patch_vmop_vtables() {
    auto& p_alloc = g_ctx.patch_vtable(HP_SLOT(VM_G1CollectForAllocation, doit),
                                       (doit_fn_t)replacement_collect_for_alloc_doit);
    if (p_alloc.is_active() && p_alloc.orig) g_orig_collect_for_alloc_doit = p_alloc.orig;
    auto& p_full = g_ctx.patch_vtable(HP_SLOT(VM_G1CollectFull, doit),
                                      (doit_fn_t)replacement_collect_full_doit);
    if (p_full.is_active() && p_full.orig) g_orig_collect_full_doit = p_full.orig;
    auto& p_mark = g_ctx.patch_vtable(HP_SLOT(VM_G1TryInitiateConcMark, doit),
                                      (doit_fn_t)replacement_conc_mark_doit);
    if (p_mark.is_active() && p_mark.orig) g_orig_conc_mark_doit = p_mark.orig;
    auto& p_conc = g_ctx.patch_vtable(HP_SLOT(VM_G1PauseConcurrent, doit),
                                      (doit_fn_t)replacement_pause_concurrent_doit);
    if (p_conc.is_active() && p_conc.orig) g_orig_pause_concurrent_doit = p_conc.orig;
    // VM_G1PauseRemark/Cleanup vtables are dead-stripped in some JDK builds —
    // probe the vtable symbol first so those builds degrade quietly instead of
    // printing find_vtable_slot ERR noise.
    if (hp::find_symbol_quiet("libjvm", vm_pause_remark_vtable)) {
        auto& p_remark = g_ctx.patch_vtable(HP_SLOT(VM_G1PauseRemark, doit),
                                            (doit_fn_t)replacement_pause_remark_doit);
        if (p_remark.is_active() && p_remark.orig) g_orig_pause_remark_doit = p_remark.orig;
    } else {
        HP_INFO("VM_G1PauseRemark vtable absent — remark suppression unavailable");
    }
    if (hp::find_symbol_quiet("libjvm", vm_pause_cleanup_vtable)) {
        auto& p_cleanup = g_ctx.patch_vtable(HP_SLOT(VM_G1PauseCleanup, doit),
                                             (doit_fn_t)replacement_pause_cleanup_doit);
        if (p_cleanup.is_active() && p_cleanup.orig) g_orig_pause_cleanup_doit = p_cleanup.orig;
    } else {
        HP_INFO("VM_G1PauseCleanup vtable absent — cleanup suppression unavailable");
    }
    return g_ctx.ok();
}

// The instance patch must only ever land on a real G1CollectedHeap: under a
// non-G1 collector Universe::_collectedHeap is a foreign heap class whose
// vtable merely carries the same inherited CollectedHeap slots. Patching it
// would silently suppress that collector's explicit GCs (System.gc() etc.) —
// the agent is G1-only by design. Verify identity before patching.
static bool is_g1_heap(void* heap_obj) {
    std::string sym = hp::make_vtable_sym("G1CollectedHeap");
    void* vt = hp::find_symbol("libjvm", sym.c_str());
    if (!vt) {
        HP_ERR("G1CollectedHeap vtable symbol not found — cannot verify heap identity");
        return false;
    }
    void** expected = (void**)vt + 2; // skip offset-to-top + RTTI (address point)
    return *(void***)heap_obj == expected;
}

static bool patch_all() {
    void* heap_field = hp::find_symbol("libjvm", hp::syms::universe_collected_heap);
    if (!heap_field) {
        HP_ERR("_collectedHeap not found");
        return false;
    }
    void* heap_obj = *(void**)heap_field;
    if (!heap_obj) {
        HP_ERR("_collectedHeap is null");
        return false;
    }
    g_g1_heap = heap_obj;

    g_attempt_at_safepoint = (attempt_at_sp_fn)hp::find_fn_by_demangled(
        HP_FN_ARGS(G1CollectedHeap, attempt_allocation_at_safepoint, unsigned long, bool));
    if (!g_attempt_at_safepoint) HP_ERR("attempt_allocation_at_safepoint not found");

    bool ok = true;
    // g_g1_patch.fake_vtable != nullptr means the same image was loaded twice
    // (dlopen caches by path): fall into patch_g1_vtable() so prepare()'s
    // "patch already prepared" guard refuses loudly instead of half-patching.
    if (is_g1_heap(heap_obj) || g_g1_patch.fake_vtable) {
        ok &= patch_g1_vtable(heap_obj);
    } else {
        HP_INFO("live heap is not a G1CollectedHeap (non-G1 collector) — "
                "heap-instance patch skipped; VM_G1* ops never dispatch there");
    }
    ok &= patch_vmop_vtables();
    return ok;
}

// ---------------------------------------------------------------------------
// Java native API implementation
// ---------------------------------------------------------------------------
static jboolean JNICALL java_disable(JNIEnv* /*env*/, jclass /*cls*/) {
    int was = g_gc_disabled.exchange(1, std::memory_order_seq_cst);
    HP_INFO("GC disabled (was %s)", was ? "already disabled" : "enabled");
    return was ? JNI_TRUE : JNI_FALSE;
}

static jboolean JNICALL java_enable(JNIEnv* /*env*/, jclass /*cls*/) {
    int was = g_gc_disabled.exchange(0, std::memory_order_seq_cst);
    HP_INFO("GC enabled (was %s)", was ? "disabled" : "already enabled");
    return was ? JNI_FALSE : JNI_TRUE;
}

static jboolean JNICALL java_isDisabled(JNIEnv* /*env*/, jclass /*cls*/) {
    return g_gc_disabled.load(std::memory_order_relaxed) ? JNI_TRUE : JNI_FALSE;
}

static jlong JNICALL java_suppressedCount(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_suppressed.load(std::memory_order_relaxed);
}

static jlong JNICALL java_forwardedCount(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_forwarded.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNativeMethods[] = {
    {const_cast<char*>("disable"), const_cast<char*>("()Z"), (void*)java_disable},
    {const_cast<char*>("enable"), const_cast<char*>("()Z"), (void*)java_enable},
    {const_cast<char*>("isDisabled"), const_cast<char*>("()Z"), (void*)java_isDisabled},
    {const_cast<char*>("suppressedCount"), const_cast<char*>("()J"), (void*)java_suppressedCount},
    {const_cast<char*>("forwardedCount"), const_cast<char*>("()J"), (void*)java_forwardedCount},
};

// ---------------------------------------------------------------------------
// JVMTI ClassPrepare callback — register natives when GcToggle is loaded
// ---------------------------------------------------------------------------
static jvmtiEnv* g_jvmti = nullptr;

static void JNICALL on_class_prepare(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread /*thread*/,
                                     jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool is_gc_toggle = strcmp(sig, "LGcToggle;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!is_gc_toggle) return;

    HP_INFO("GcToggle class loaded — registering native methods");
    if (jni->RegisterNatives(klass, kNativeMethods,
                             (jint)(sizeof(kNativeMethods) / sizeof(kNativeMethods[0]))) < 0)
        HP_ERR("gc-toggle: RegisterNatives failed — native API unusable");
}

// ---------------------------------------------------------------------------
// JVMTI entry points
// ---------------------------------------------------------------------------
static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/, jthread /*thread*/) {
    HP_INFO("VMInit — patching vtables");
    if (!patch_all()) HP_ERR("gc-toggle: one or more patches failed — suppression may be partial");
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_g1_patch.shutdown();
    g_ctx.shutdown();
    HP_INFO("VMDeath — all patches restored");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("GetEnv failed");
        return JNI_ERR;
    }

    jvmtiCapabilities caps{};
    caps.can_generate_all_class_hook_events = 1;
    if (!hp::add_capabilities(g_jvmti, "gc-toggle", &caps)) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.ClassPrepare = on_class_prepare;
    if (!hp::setup_events(g_jvmti, "gc-toggle", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;

    HP_INFO("agent loaded");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    on_vm_death(nullptr, nullptr);
}
