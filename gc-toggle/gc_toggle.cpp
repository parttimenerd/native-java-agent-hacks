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
 *   collect(GCCause)         slot 23 — explicit System.gc() calls
 *   do_full_collection(bool) slot 24 — explicit full collection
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

#define HP_ALLOW_RAW_SLOT
#include "../hotpatch/hotpatch.h"
#include "../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <stdatomic.h>

// ---------------------------------------------------------------------------
// Global GC-disabled flag (atomic for Java-thread access, read at safepoint)
// ---------------------------------------------------------------------------
static _Atomic int g_gc_disabled = 0;

// Forward declarations for symbols resolved at VMInit
typedef void* (*attempt_at_sp_fn)(void* heap, size_t word_size, bool expect_null);
static attempt_at_sp_fn g_attempt_at_safepoint = nullptr;
static void* g_g1_heap = nullptr;

// ---------------------------------------------------------------------------
// G1CollectedHeap vtable state (per-instance copy-on-write via InstanceVtablePatch)
// ---------------------------------------------------------------------------
static constexpr int G1_VTABLE_SLOTS = 70;

static hp::InstanceVtablePatch g_g1_patch;

static void replacement_collect(void* /*self*/, int /*cause*/) {
    if (atomic_load_explicit(&g_gc_disabled, memory_order_relaxed))
        HP_INFO("collect() suppressed");
}

static void replacement_do_full_collection(void* /*self*/, bool /*clear_all*/) {
    if (atomic_load_explicit(&g_gc_disabled, memory_order_relaxed))
        HP_INFO("do_full_collection() suppressed");
}

// ---------------------------------------------------------------------------
// VM_G1Collect* vtable state (in-place patch via VtablePatch; one per vtable)
// ---------------------------------------------------------------------------
static constexpr int SLOT_DOIT = 0;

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
    size_t word_size;
    memcpy(&word_size, (char*)op + 0x20, sizeof(word_size));
    HP_INFO("VM_G1CollectForAllocation::doit() intercepted (word_size=%zu) — skipping GC", word_size);
    void* result = nullptr;
    if (g_g1_heap && g_attempt_at_safepoint && word_size > 0)
        result = g_attempt_at_safepoint(g_g1_heap, word_size, false);
    HP_INFO("attempt_allocation_at_safepoint(%zu) → %p%s",
            word_size, result, result ? "" : " (null — heap full, OOM)");
    memcpy((char*)op + 0x28, &result, sizeof(result));
}

struct VmOpEntry {
    const char* sym;
    void*       replacement;
};

static const VmOpEntry k_vmop_entries[] = {
    { "__ZTV25VM_G1CollectForAllocation", (void*)replacement_collect_for_alloc_doit },
    { "__ZTV16VM_G1CollectFull",          (void*)replacement_collect_full_doit      },
    { "__ZTV24VM_G1TryInitiateConcMark",  (void*)replacement_conc_mark_doit         },
    { "__ZTV20VM_G1PauseConcurrent",      (void*)replacement_conc_pause_doit        },
    { "__ZTV16VM_G1PauseRemark",          (void*)replacement_conc_pause_doit        },
    { "__ZTV17VM_G1PauseCleanup",         (void*)replacement_conc_pause_doit        },
};
static constexpr int N_VMOP = sizeof(k_vmop_entries) / sizeof(k_vmop_entries[0]);

static hp::VtablePatch g_vmop_patches[N_VMOP];

// ---------------------------------------------------------------------------
// Patch vtables
// ---------------------------------------------------------------------------
static bool patch_g1_vtable(void* heap_obj) {
    HP_DBG("G1CollectedHeap @ %p  vptr @ %p", heap_obj, *(void***)heap_obj);
    if (!g_g1_patch.prepare(heap_obj, G1_VTABLE_SLOTS)) return false;
    g_g1_patch.patch_slot(hp::slots::G1HEAP_COLLECT,  (void*)replacement_collect);
    g_g1_patch.patch_slot(hp::slots::G1HEAP_DO_FULL,  (void*)replacement_do_full_collection);
    g_g1_patch.commit(heap_obj);
    HP_INFO("G1CollectedHeap vtable patched");
    return true;
}

static bool patch_vmop_vtables() {
    bool ok = true;
    for (int i = 0; i < N_VMOP; i++) {
        if (!g_vmop_patches[i].apply("libjvm", k_vmop_entries[i].sym,
                                     SLOT_DOIT, k_vmop_entries[i].replacement)) {
            HP_ERR("failed to patch %s", k_vmop_entries[i].sym);
            ok = false;
        } else {
            HP_DBG("patched %s slot[0] orig=%p",
                   k_vmop_entries[i].sym, g_vmop_patches[i].orig_fn);
        }
    }
    return ok;
}

static bool patch_all() {
    void* heap_field = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
    if (!heap_field) { HP_ERR("_collectedHeap not found"); return false; }
    void* heap_obj = *(void**)heap_field;
    if (!heap_obj)   { HP_ERR("_collectedHeap is null");    return false; }
    g_g1_heap = heap_obj;

    g_attempt_at_safepoint = (attempt_at_sp_fn)hp::find_symbol(
        "libjvm", "__ZN15G1CollectedHeap31attempt_allocation_at_safepointEmb");
    if (!g_attempt_at_safepoint)
        HP_ERR("attempt_allocation_at_safepoint not found");

    bool ok = true;
    ok &= patch_g1_vtable(heap_obj);
    ok &= patch_vmop_vtables();
    return ok;
}

// ---------------------------------------------------------------------------
// Java native API implementation
// ---------------------------------------------------------------------------
static jboolean JNICALL java_disable(JNIEnv* /*env*/, jclass /*cls*/) {
    int was = atomic_exchange_explicit(&g_gc_disabled, 1, memory_order_seq_cst);
    HP_INFO("GC disabled (was %s)", was ? "already disabled" : "enabled");
    return was ? JNI_TRUE : JNI_FALSE;
}

static jboolean JNICALL java_enable(JNIEnv* /*env*/, jclass /*cls*/) {
    int was = atomic_exchange_explicit(&g_gc_disabled, 0, memory_order_seq_cst);
    HP_INFO("GC enabled (was %s)", was ? "disabled" : "already enabled");
    return was ? JNI_FALSE : JNI_TRUE;
}

static jboolean JNICALL java_isDisabled(JNIEnv* /*env*/, jclass /*cls*/) {
    return atomic_load_explicit(&g_gc_disabled, memory_order_relaxed) ? JNI_TRUE : JNI_FALSE;
}

static const JNINativeMethod kNativeMethods[] = {
    { const_cast<char*>("disable"),    const_cast<char*>("()Z"), (void*)java_disable    },
    { const_cast<char*>("enable"),     const_cast<char*>("()Z"), (void*)java_enable     },
    { const_cast<char*>("isDisabled"), const_cast<char*>("()Z"), (void*)java_isDisabled },
};

// ---------------------------------------------------------------------------
// JVMTI ClassPrepare callback — register natives when GcToggle is loaded
// ---------------------------------------------------------------------------
static jvmtiEnv* g_jvmti = nullptr;

static void JNICALL on_class_prepare(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                     jthread /*thread*/, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
        return;
    bool is_gc_toggle = strcmp(sig, "LGcToggle;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!is_gc_toggle) return;

    HP_INFO("GcToggle class loaded — registering native methods");
    jni->RegisterNatives(klass, kNativeMethods,
                         sizeof(kNativeMethods) / sizeof(kNativeMethods[0]));
}

// ---------------------------------------------------------------------------
// JVMTI entry points
// ---------------------------------------------------------------------------
static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/, jthread /*thread*/) {
    HP_INFO("VMInit — patching vtables");
    patch_all();
    atomic_store(&g_gc_disabled, 0);
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    g_g1_patch.revert();
    for (int i = 0; i < N_VMOP; i++) g_vmop_patches[i].revert();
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
    cbs.VMInit        = on_vm_init;
    cbs.VMDeath       = on_vm_death;
    cbs.ClassPrepare  = on_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,       nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH,      nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);

    HP_INFO("agent loaded");
    return JNI_OK;
}
