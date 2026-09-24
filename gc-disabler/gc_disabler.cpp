/*
 * gc_disabler: JVMTI agent that suppresses all G1GC pauses by patching two vtables.
 *
 * Patch 1 — G1CollectedHeap vtable (per-instance copy-on-write):
 *   collect(GCCause)         → no-op  (explicit System.gc() etc.)
 *   do_full_collection(bool) → no-op
 *
 * Patch 2 — VM_G1CollectForAllocation vtable (slot 0, in-place via vm_protect):
 *   doit() → replacement_collect_for_alloc_doit()
 *
 * Patch 3 — VM_G1CollectFull vtable (slot 0, in-place via vm_protect):
 *   doit() → replacement_collect_full_doit()
 *
 * The replacement doit() for VM_G1CollectForAllocation skips GC and calls
 * attempt_allocation_at_safepoint() directly. Returns null if heap is full → OOM.
 *
 * Struct layout of VM_G1CollectForAllocation (verified via constructor disassembly):
 *   +0x20  _word_size (size_t)
 *   +0x28  _result (HeapWord*)
 *
 * Verified on: SapMachine 25 aarch64 macOS.
 *
 * Note: this is a reference implementation. For a toggleable version with a Java API
 * see gc-toggle/.
 */

#include "../hotpatch/hotpatch.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>

// ---------------------------------------------------------------------------
// G1CollectedHeap vtable (per-instance copy-on-write)
// ---------------------------------------------------------------------------
static hp::InstanceVtablePatch g_g1_patch;

static void replacement_collect(void* /*self*/, int /*cause*/) {
    HP_INFO("collect() suppressed");
}

static void replacement_do_full_collection(void* /*self*/, bool /*clear_all*/) {
    HP_INFO("do_full_collection() suppressed");
}

// ---------------------------------------------------------------------------
// VM_G1CollectForAllocation / VM_G1CollectFull vtables (in-place via AgentContext)
// ---------------------------------------------------------------------------
static hp::AgentContext g_ctx("gc-disabler");

typedef void* (*attempt_at_sp_fn)(void* heap, size_t word_size, bool expect_null);
static attempt_at_sp_fn g_attempt_at_safepoint = nullptr;
static void* g_g1_heap = nullptr;

// VM_G1CollectForAllocation field layout (gcVMOperations.hpp, SapMachine 25
// aarch64 — this class is not in gHotSpotVMStructs, offsets verified by
// disassembly):  +0x20 = _word_size (size_t), +0x28 = _result (HeapWord*)
static void replacement_collect_for_alloc_doit(void* op) {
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

static void replacement_collect_full_doit(void* /*op*/) {
    HP_INFO("VM_G1CollectFull::doit() suppressed");
}

typedef void (*doit_fn_t)(void*);

// ---------------------------------------------------------------------------
// Patch vtables at VMInit
// ---------------------------------------------------------------------------
static bool patch_vtables() {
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

    HP_DBG("G1CollectedHeap @ %p  vptr @ %p", heap_obj, *(void***)heap_obj);

    // Auto-size the per-instance vtable copy from the loaded vtable
    // libjvm symbols: G1CollectedHeap::collect(GCCause::Cause) — single overload,
    // args verified.
    if (!g_g1_patch.prepare(heap_obj, HP_SLOT_ARGS(G1CollectedHeap, collect, GCCause::Cause)))
        return false;
    g_g1_patch.patch_slot(HP_SLOT_ARGS(G1CollectedHeap, collect, GCCause::Cause),
                          (void*)replacement_collect);
    // G1CollectedHeap::do_full_collection(bool) — the other overload
    // do_full_collection(bool, bool, unsigned long) is not virtual; arg "bool" anchors
    // both, but only the single-arg override exists in the vtable.
    g_g1_patch.patch_slot(HP_SLOT_ARGS(G1CollectedHeap, do_full_collection, bool),
                          (void*)replacement_do_full_collection);
    g_g1_patch.commit(heap_obj);
    HP_INFO("G1CollectedHeap vtable patched");

    g_ctx.patch_vtable(HP_SLOT(VM_G1CollectForAllocation, doit),
                       (doit_fn_t)replacement_collect_for_alloc_doit);
    g_ctx.patch_vtable(HP_SLOT(VM_G1CollectFull, doit), (doit_fn_t)replacement_collect_full_doit);
    if (g_ctx.ok()) HP_INFO("VM-op vtables patched");
    return g_ctx.ok();
}

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------
static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/, jthread /*thread*/) {
    HP_INFO("VMInit — patching vtables");
    patch_vtables();
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    g_g1_patch.shutdown();
    g_ctx.shutdown();
    HP_INFO("VMDeath — vtables restored");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("GetEnv failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    HP_INFO("agent loaded");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
