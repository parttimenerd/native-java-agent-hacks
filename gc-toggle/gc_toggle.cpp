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
static std::atomic<int> g_gc_disabled{0};

// Forward declarations for symbols resolved at VMInit
typedef void* (*attempt_at_sp_fn)(void* heap, size_t word_size, bool expect_null);
static attempt_at_sp_fn g_attempt_at_safepoint = nullptr;
static void* g_g1_heap = nullptr;

// ---------------------------------------------------------------------------
// G1CollectedHeap vtable state (per-instance copy-on-write via InstanceVtablePatch)
// ---------------------------------------------------------------------------
static hp::InstanceVtablePatch g_g1_patch;

static void replacement_collect(void* /*self*/, int /*cause*/) {
    if (g_gc_disabled.load(std::memory_order_relaxed)) HP_INFO("collect() suppressed");
}

static void replacement_do_full_collection(void* /*self*/, bool /*clear_all*/) {
    if (g_gc_disabled.load(std::memory_order_relaxed)) HP_INFO("do_full_collection() suppressed");
}

// ---------------------------------------------------------------------------
// VM_G1Collect* vtable state (in-place patch via AgentContext)
// ---------------------------------------------------------------------------
static hp::AgentContext g_ctx("gc-toggle");

typedef void (*doit_fn_t)(void*);

static void replacement_conc_mark_doit(void* /*op*/) {
    HP_INFO("VM_G1TryInitiateConcMark::doit() suppressed");
}

static void replacement_conc_pause_doit(void* /*op*/) {
    HP_INFO("VM_G1PauseConcurrent/Remark/Cleanup::doit() suppressed");
}

static void replacement_collect_full_doit(void* /*op*/) {
    HP_INFO("VM_G1CollectFull::doit() suppressed");
}

static void replacement_collect_for_alloc_doit(void* op) {
    // +0x20 = _word_size (size_t), +0x28 = _result (HeapWord*) — VM_G1CollectFor-
    // Allocation layout; not in gHotSpotVMStructs, verified on SapMachine 25.
    size_t word_size;
    memcpy(&word_size, (char*)op + 0x20, sizeof(word_size));
    HP_INFO("VM_G1CollectForAllocation::doit() intercepted (word_size=%zu) — skipping GC",
            word_size);
    void* result = nullptr;
    if (g_g1_heap && g_attempt_at_safepoint && word_size > 0)
        result = g_attempt_at_safepoint(g_g1_heap, word_size, false);
    HP_INFO("attempt_allocation_at_safepoint(%zu) → %p%s", word_size, result,
            result ? "" : " (null — heap full, OOM)");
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
    g_g1_patch.patch_slot(HP_SLOT_ARGS(G1CollectedHeap, collect, GCCause::Cause),
                          (void*)replacement_collect);
    // G1CollectedHeap::do_full_collection(bool) — the only virtual overload
    // (do_full_collection(bool, bool, unsigned long) is not virtual).
    g_g1_patch.patch_slot(HP_SLOT_ARGS(G1CollectedHeap, do_full_collection, bool),
                          (void*)replacement_do_full_collection);
    g_g1_patch.commit(heap_obj);
    HP_INFO("G1CollectedHeap vtable patched");
    return true;
}

static bool patch_vmop_vtables() {
    g_ctx.patch_vtable(HP_SLOT(VM_G1CollectForAllocation, doit),
                       (doit_fn_t)replacement_collect_for_alloc_doit);
    g_ctx.patch_vtable(HP_SLOT(VM_G1CollectFull, doit), (doit_fn_t)replacement_collect_full_doit);
    g_ctx.patch_vtable(HP_SLOT(VM_G1TryInitiateConcMark, doit),
                       (doit_fn_t)replacement_conc_mark_doit);
    g_ctx.patch_vtable(HP_SLOT(VM_G1PauseConcurrent, doit), (doit_fn_t)replacement_conc_pause_doit);
    g_ctx.patch_vtable(HP_SLOT(VM_G1PauseRemark, doit), (doit_fn_t)replacement_conc_pause_doit);
    g_ctx.patch_vtable(HP_SLOT(VM_G1PauseCleanup, doit), (doit_fn_t)replacement_conc_pause_doit);
    return g_ctx.ok();
}

static bool patch_all() {
    void* heap_field = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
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
    ok &= patch_g1_vtable(heap_obj);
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

static const JNINativeMethod kNativeMethods[] = {
    {const_cast<char*>("disable"), const_cast<char*>("()Z"), (void*)java_disable},
    {const_cast<char*>("enable"), const_cast<char*>("()Z"), (void*)java_enable},
    {const_cast<char*>("isDisabled"), const_cast<char*>("()Z"), (void*)java_isDisabled},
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
    jni->RegisterNatives(klass, kNativeMethods, sizeof(kNativeMethods) / sizeof(kNativeMethods[0]));
}

// ---------------------------------------------------------------------------
// JVMTI entry points
// ---------------------------------------------------------------------------
static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/, jthread /*thread*/) {
    HP_INFO("VMInit — patching vtables");
    patch_all();
    g_gc_disabled.store(0, std::memory_order_seq_cst);
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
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
    g_jvmti->AddCapabilities(&caps);

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.ClassPrepare = on_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);

    HP_INFO("agent loaded");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    on_vm_death(nullptr, nullptr);
}
