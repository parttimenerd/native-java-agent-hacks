/*
 * gc_disabler: JVMTI agent that suppresses all G1GC pauses by patching two vtables.
 *
 * Patch 1 — G1CollectedHeap vtable (slots 23 and 24, per-instance copy-on-write):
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
static constexpr int G1_VTABLE_SLOTS = 70;
static constexpr int SLOT_COLLECT    = 23;
static constexpr int SLOT_DO_FULL    = 24;

static hp::InstanceVtablePatch g_g1_patch;

static void replacement_collect(void* /*self*/, int /*cause*/) {
    fprintf(stderr, "gc_disabler: collect() suppressed\n");
}

static void replacement_do_full_collection(void* /*self*/, bool /*clear_all*/) {
    fprintf(stderr, "gc_disabler: do_full_collection() suppressed\n");
}

// ---------------------------------------------------------------------------
// VM_G1CollectForAllocation / VM_G1CollectFull vtables (in-place via VtablePatch)
// ---------------------------------------------------------------------------
static constexpr int SLOT_DOIT = 0;

static hp::VtablePatch g_vmop_patch;
static hp::VtablePatch g_vmfull_patch;

typedef void* (*attempt_at_sp_fn)(void* heap, size_t word_size, bool expect_null);
static attempt_at_sp_fn g_attempt_at_safepoint = nullptr;
static void* g_g1_heap = nullptr;

static void replacement_collect_for_alloc_doit(void* op) {
    size_t word_size;
    memcpy(&word_size, (char*)op + 0x20, sizeof(word_size));
    fprintf(stderr, "gc_disabler: VM_G1CollectForAllocation::doit() intercepted"
            " (word_size=%zu) — skipping GC\n", word_size);
    void* result = nullptr;
    if (g_g1_heap && g_attempt_at_safepoint && word_size > 0)
        result = g_attempt_at_safepoint(g_g1_heap, word_size, false);
    fprintf(stderr, "gc_disabler: attempt_allocation_at_safepoint(%zu) → %p%s\n",
            word_size, result, result ? "" : " (null — heap full, OOM)");
    memcpy((char*)op + 0x28, &result, sizeof(result));
}

static void replacement_collect_full_doit(void* /*op*/) {
    fprintf(stderr, "gc_disabler: VM_G1CollectFull::doit() suppressed\n");
}

// ---------------------------------------------------------------------------
// Patch vtables at VMInit
// ---------------------------------------------------------------------------
static bool patch_vtables() {
    void* heap_field = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
    if (!heap_field) { fprintf(stderr, "gc_disabler: _collectedHeap not found\n"); return false; }
    void* heap_obj = *(void**)heap_field;
    if (!heap_obj)   { fprintf(stderr, "gc_disabler: _collectedHeap is null\n");   return false; }
    g_g1_heap = heap_obj;

    g_attempt_at_safepoint = (attempt_at_sp_fn)hp::find_symbol(
        "libjvm", "__ZN15G1CollectedHeap31attempt_allocation_at_safepointEmb");
    if (!g_attempt_at_safepoint)
        fprintf(stderr, "gc_disabler: attempt_allocation_at_safepoint not found\n");

    // Patch G1CollectedHeap (per-instance copy-on-write)
    fprintf(stderr, "gc_disabler: G1CollectedHeap @ %p  vptr @ %p\n",
            heap_obj, *(void***)heap_obj);
    if (!g_g1_patch.prepare(heap_obj, G1_VTABLE_SLOTS)) return false;
    g_g1_patch.patch_slot(SLOT_COLLECT, (void*)replacement_collect);
    g_g1_patch.patch_slot(SLOT_DO_FULL, (void*)replacement_do_full_collection);
    g_g1_patch.commit(heap_obj);
    fprintf(stderr, "gc_disabler: G1CollectedHeap vtable patched (slots %d, %d)\n",
            SLOT_COLLECT, SLOT_DO_FULL);

    // Patch VM-op vtables in-place
    bool ok = true;
    ok &= g_vmop_patch.apply("libjvm", "__ZTV25VM_G1CollectForAllocation",
                             SLOT_DOIT, (void*)replacement_collect_for_alloc_doit);
    ok &= g_vmfull_patch.apply("libjvm", "__ZTV16VM_G1CollectFull",
                               SLOT_DOIT, (void*)replacement_collect_full_doit);
    if (ok) fprintf(stderr, "gc_disabler: VM-op vtables patched\n");
    return ok;
}

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------
static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/, jthread /*thread*/) {
    fprintf(stderr, "gc_disabler: VMInit — patching vtables\n");
    patch_vtables();
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    g_g1_patch.revert();
    g_vmop_patch.revert();
    g_vmfull_patch.revert();
    fprintf(stderr, "gc_disabler: VMDeath — vtables restored\n");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* /*options*/, void* /*reserved*/) {
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        fprintf(stderr, "gc_disabler: GetEnv failed\n");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = on_vm_init;
    cbs.VMDeath = on_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    fprintf(stderr, "gc_disabler: agent loaded\n");
    return JNI_OK;
}
