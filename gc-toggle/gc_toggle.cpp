/*
 * gc_toggle: JVMTI agent that lets Java code switch G1 stop-the-world GC pauses
 * off and on at runtime (GcToggle.disable() / GcToggle.enable()).
 *
 * How: vtable surgery gated by one atomic flag (g_gc_disabled). Every hook
 * checks the flag; when GC is enabled it forwards to the original JVM code.
 *
 *   Shared vtables, patched in place (hp::VtablePatch via hp::AgentContext):
 *     VM_G1CollectForAllocation::doit() — allocation-triggered young GC.
 *         Disabled: satisfy the allocation with a fresh region via
 *         G1CollectedHeap::attempt_allocation_at_safepoint() instead of
 *         collecting; forward to the real GC once that fails (heap full), so
 *         suppression never starves the JVM of its genuine OOM handling.
 *     VM_G1CollectFull::doit()          — full GC.           Disabled: dropped.
 *     VM_G1TryInitiateConcMark::doit()  — start conc. mark.  Always forwarded.
 *     VM_G1PauseRemark / VM_G1PauseCleanup — the concurrent cycle's pauses
 *         (doit() inherited from VM_G1PauseConcurrent).     Always forwarded.
 *
 *   Per-instance vtable copy of the G1CollectedHeap singleton
 *   (hp::InstanceVtablePatch):
 *     collect(GCCause::Cause) — System.gc() and friends.    Disabled: dropped.
 *     do_full_collection(bool) — explicit full collection.  Disabled: dropped.
 *
 * Why concurrent-cycle ops are never suppressed: skipping them leaves G1's
 * concurrent-mark state machine half-done (remark/cleanup are what complete a
 * marking cycle), and dropping VM_G1TryInitiateConcMark makes G1 retry it in a
 * tight loop under allocation pressure. They are hooked only so that
 * GcToggle.forwardedCount() observes them.
 *
 * Java API (natives registered from the ClassPrepare event of class GcToggle):
 *   static native boolean disable()      — suppress GC; returns previous state
 *   static native boolean enable()       — resume GC; returns previous state
 *   static native boolean isDisabled()   — query suppression state
 *   static native long suppressedCount() — GC attempts swallowed so far
 *   static native long forwardedCount()  — GC attempts forwarded so far
 *
 * G1-only: under another collector the VM_G1* ops never run and the heap
 * instance patch is skipped (see is_g1_heap), so the agent is a no-op.
 *
 * Verified on: SapMachine 25 aarch64 macOS, SapMachine 25 x86_64 Linux.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <atomic>

// ---------------------------------------------------------------------------
// Global GC-disabled flag (atomic for Java-thread access, read at safepoint)
// ---------------------------------------------------------------------------
static std::atomic<bool> g_gc_disabled{false};

// Observability for the demo/tests: how many GC attempts were suppressed vs
// forwarded to the JVM's real implementation.
static std::atomic<long> g_suppressed{0};
static std::atomic<long> g_forwarded{0};

static inline bool gc_disabled() {
    return g_gc_disabled.load(std::memory_order_relaxed);
}

static inline void count_suppressed() {
    g_suppressed.fetch_add(1, std::memory_order_relaxed);
}
static inline void count_forwarded() {
    g_forwarded.fetch_add(1, std::memory_order_relaxed);
}

static inline bool suppress_if_disabled(const char* what) {
    if (!gc_disabled()) return false;
    count_suppressed();
    HP_INFO("%s suppressed", what);
    return true;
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
    if (suppress_if_disabled("collect()")) return;
    count_forwarded();
    if (g_orig_collect) g_orig_collect(self, cause);
}

static void replacement_do_full_collection(void* self, bool clear_all) {
    if (suppress_if_disabled("do_full_collection()")) return;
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

#define HP_GC_TOGGLE_OP_HOOK(NAME, ORIG, LABEL)                                                    \
    static void NAME(void* op) {                                                                   \
        if (suppress_if_disabled(LABEL)) return;                                                   \
        count_forwarded();                                                                         \
        if (ORIG) ORIG(op);                                                                        \
    }

// Concurrent-cycle ops are ALWAYS forwarded, never suppressed: they drive G1's
// concurrent mark/remark/cleanup state machine, which must complete regardless
// of STW-pause suppression. Suppressing VM_G1TryInitiateConcMark spins G1 under
// allocation pressure; suppressing the remark/cleanup pauses leaves a marking
// cycle half-done (guarantee(!mark_or_rebuild_in_progress()) fails). On JDK 26+
// remark/cleanup doit() is literally VM_G1PauseConcurrent::doit(). We still hook
// them so forwardedCount() can observe the concurrent cycle while GC is "off".
#define HP_GC_TOGGLE_FORWARD_HOOK(NAME, ORIG)                                                      \
    static void NAME(void* op) {                                                                   \
        count_forwarded();                                                                         \
        if (ORIG) ORIG(op);                                                                        \
    }
HP_GC_TOGGLE_FORWARD_HOOK(replacement_conc_mark_doit, g_orig_conc_mark_doit)
HP_GC_TOGGLE_FORWARD_HOOK(replacement_pause_concurrent_doit, g_orig_pause_concurrent_doit)
HP_GC_TOGGLE_FORWARD_HOOK(replacement_pause_remark_doit, g_orig_pause_remark_doit)
HP_GC_TOGGLE_FORWARD_HOOK(replacement_pause_cleanup_doit, g_orig_pause_cleanup_doit)

// VM_G1CollectFull (explicit full GC) IS suppressed when disabled.
HP_GC_TOGGLE_OP_HOOK(replacement_collect_full_doit, g_orig_collect_full_doit,
                     "VM_G1CollectFull::doit()")

static void replacement_collect_for_alloc_doit(void* op) {
    if (!gc_disabled()) {
        count_forwarded();
        if (g_orig_collect_for_alloc_doit) g_orig_collect_for_alloc_doit(op);
        return;
    }
    // VM_CollectForAllocation layout (NOT in gHotSpotVMStructs — discovered by
    // disassembling the constructor on each JDK version):
    //
    //   JDK 25 (SapMachine 25):
    //     VM_Operation:            vptr@0x00, _calling_thread@0x08
    //     VM_GC_Operation (no VM_GC_Sync_Operation intermediate):
    //       _gc_count_before@0x10, _full_gc_count_before@0x14,
    //       _full@0x18, _prologue_succeeded@0x19, _gc_cause@0x1c
    //     VM_CollectForAllocation: _word_size@0x20, _result@0x28
    //
    //   JDK 21 (SapMachine 21): VM_GC_Sync_Operation adds 8 bytes before
    //   VM_CollectForAllocation's own fields, shifting them by +0x08:
    //     VM_CollectForAllocation: _word_size@0x28, _result@0x30
    //
    // A layout probe tries both known variants on first use and locks in
    // whichever satisfies: _result==nullptr AND _word_size in (0, 2^33).
    // If neither satisfies, suppression is disabled and the op is forwarded.
    static std::atomic<uint8_t> g_layout_state{0}; // 0=unchecked 1=v25 2=v21 3=bogus
    static size_t g_off_word_size = 0;
    static size_t g_off_result = 0;
    uint8_t st = g_layout_state.load(std::memory_order_acquire);
    if (st == 0) {
        // Try JDK 25 layout first (+0x20/+0x28), then JDK 21 (+0x28/+0x30)
        struct Layout {
            size_t off_ws;
            size_t off_res;
            uint8_t tag;
        };
        static constexpr Layout layouts[] = {{0x20, 0x28, 1}, {0x28, 0x30, 2}};
        uint8_t chosen = 3;
        size_t chosen_ws = 0, chosen_res = 0;
        for (auto& lay : layouts) {
            size_t probe_words = 0;
            void* probe_result = reinterpret_cast<void*>(0x1);
            memcpy(&probe_words, (char*)op + lay.off_ws, sizeof(probe_words));
            memcpy(&probe_result, (char*)op + lay.off_res, sizeof(probe_result));
            if (probe_result == nullptr && probe_words > 0 && probe_words < (size_t{1} << 33)) {
                chosen = lay.tag;
                chosen_ws = lay.off_ws;
                chosen_res = lay.off_res;
                break;
            }
        }
        if (chosen != 3) {
            g_off_word_size = chosen_ws;
            g_off_result = chosen_res;
            HP_INFO("VM_CollectForAllocation layout: _word_size@+0x%zx _result@+0x%zx", chosen_ws,
                    chosen_res);
        } else {
            size_t fallback_ws = 0;
            void* fallback_res = reinterpret_cast<void*>(0x1);
            memcpy(&fallback_ws, (char*)op + 0x20, sizeof(fallback_ws));
            memcpy(&fallback_res, (char*)op + 0x28, sizeof(fallback_res));
            HP_ERR("VM_CollectForAllocation layout probe failed "
                   "(tried +0x20: ws=%zu res=%p; +0x28: ...) — suppression disabled",
                   fallback_ws, fallback_res);
        }
        g_layout_state.store(chosen, std::memory_order_release);
        st = chosen;
    }
    if (st == 3) {
        count_forwarded();
        if (g_orig_collect_for_alloc_doit) g_orig_collect_for_alloc_doit(op);
        return;
    }
    size_t word_size = 0;
    memcpy(&word_size, (char*)op + g_off_word_size, sizeof(word_size));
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
    memcpy((char*)op + g_off_result, &result, sizeof(result));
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

// VM_G1PauseRemark::doit() / VM_G1PauseCleanup::doit() — present as own symbols
// on SapMachine 25, inherited (hence absent here) on JDK 26+. Probed quietly to
// decide whether to patch the own slot or the inherited one.
HP_MANGLE(vm_g1_pause_remark_doit, "__ZN16VM_G1PauseRemark4doitEv");
HP_MANGLE(vm_g1_pause_cleanup_doit, "__ZN17VM_G1PauseCleanup4doitEv");

// Patch a best-effort VM_G1Pause* doit() slot. Skips quietly (without failing
// the agent) when the vtable is dead-stripped; otherwise picks the own vs.
// inherited slot spec by probing the own doit() symbol.
static void patch_pause_op(hp::VtableSymbol vtable, hp::MangledSymbol own_doit,
                           const hp::SlotSpec& own_slot, const hp::SlotSpec& inherited_slot,
                           doit_fn_t hook, doit_fn_t& orig_out, const char* label) {
    if (!hp::find_symbol("libjvm", vtable, true)) {
        HP_INFO("%s vtable absent — suppression unavailable", label);
        return;
    }
    const hp::SlotSpec& slot =
        hp::find_symbol("libjvm", own_doit, true) ? own_slot : inherited_slot;
    auto& p = g_ctx.patch_vtable(slot, hook);
    if (p.is_active() && p.orig) orig_out = p.orig;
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
    // VM_G1PauseRemark / VM_G1PauseCleanup are best-effort:
    //  - their vtables are dead-stripped on some JDK builds (absent → skip), and
    //  - doit() is their own method on SapMachine 25 but inherited from
    //    VM_G1PauseConcurrent on JDK 26+.
    // Probe the own doit() symbol to pick the right slot spec, and skip (without
    // failing the whole agent) when the vtable is absent — the concurrent cycle
    // still runs; only the extra forwarded-count observability is lost.
    patch_pause_op(
        HP_VTABLE(VM_G1PauseRemark), vm_g1_pause_remark_doit, HP_SLOT(VM_G1PauseRemark, doit),
        HP_SLOT_INHERITED(VM_G1PauseRemark, VM_G1PauseConcurrent, doit),
        (doit_fn_t)replacement_pause_remark_doit, g_orig_pause_remark_doit, "VM_G1PauseRemark");
    patch_pause_op(
        HP_VTABLE(VM_G1PauseCleanup), vm_g1_pause_cleanup_doit, HP_SLOT(VM_G1PauseCleanup, doit),
        HP_SLOT_INHERITED(VM_G1PauseCleanup, VM_G1PauseConcurrent, doit),
        (doit_fn_t)replacement_pause_cleanup_doit, g_orig_pause_cleanup_doit, "VM_G1PauseCleanup");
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
    bool was = g_gc_disabled.exchange(true, std::memory_order_seq_cst);
    HP_INFO("GC disabled (was %s)", was ? "already disabled" : "enabled");
    return was ? JNI_TRUE : JNI_FALSE;
}

static jboolean JNICALL java_enable(JNIEnv* /*env*/, jclass /*cls*/) {
    bool was = g_gc_disabled.exchange(false, std::memory_order_seq_cst);
    HP_INFO("GC enabled (was %s)", was ? "disabled" : "already enabled");
    return was ? JNI_TRUE : JNI_FALSE;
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
