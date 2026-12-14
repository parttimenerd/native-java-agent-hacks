/*
 * hello-patch — minimal hp::InstanceVtablePatch demo.
 *
 * Gives the live G1CollectedHeap singleton (Universe::_collectedHeap) a private
 * vtable copy in which the name() slot points at replacement_name(), so
 * heap->name() returns "[patched] G1" instead of "G1".  The shared
 * G1CollectedHeap vtable is never written.
 *
 *     heap object                 shared G1CollectedHeap vtable (untouched)
 *     ┌──────────┐                ┌──────────────────────────────┐
 *     │ vptr ─┐  │                │ slot N: G1CollectedHeap::name│
 *     └───────┼──┘                └──────────────────────────────┘
 *             │                                  ▲
 *             ▼                                  │ original_name_fn()
 *     private vtable copy (malloc'd)             │
 *     ┌──────────────────────────────┐           │
 *     │ slot N: replacement_name ────┼──► "[patched] " + original → "[patched] G1"
 *     │ (all other slots copied)     │
 *     └──────────────────────────────┘
 *
 * On VMInit the agent installs the patch and proves it by calling name() the
 * way HotSpot does — load the object's vptr, index the slot, call — then logs
 * the result.  On VMDeath (or Agent_OnUnload) it restores the original vptr
 * and logs how often the replacement ran.
 *
 * Only G1 is supported: with another collector the heap object is not a
 * G1CollectedHeap, so the agent logs that and installs nothing.
 *
 * Options: hotpatch log level — quiet (errors only) | verbose | trace, e.g.
 *   -agentpath:build/libhello_patch.dylib=quiet
 * (or HOTPATCH_LOG=error|info|debug|trace in the environment).
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <atomic>
#include <jvmti.h>

using name_fn_t = const char* (*)(void* self);

static hp::InstanceVtablePatch g_patch;
static std::atomic<long> g_calls{0};

static name_fn_t original_name_fn() {
    return reinterpret_cast<name_fn_t>(g_patch.orig);
}

// Installed in the heap object's private vtable.  name() may be called from
// several threads concurrently; a thread_local buffer avoids a data race
// without allocating.
static const char* replacement_name(void* self) {
    thread_local char buf[256];
    snprintf(buf, sizeof buf, "[patched] %s", original_name_fn()(self));
    g_calls.fetch_add(1, std::memory_order_relaxed);
    return buf;
}

// Universe::_collectedHeap, or nullptr if it cannot be resolved / is not G1.
static void* resolve_g1_heap() {
    void* heap_field = hp::find_symbol("libjvm", hp::syms::universe_collected_heap);
    if (!heap_field) {
        HP_ERR("hello-patch: Universe::_collectedHeap symbol not found");
        return nullptr;
    }
    void* heap_obj = *reinterpret_cast<void**>(heap_field);
    if (!heap_obj) {
        HP_ERR("hello-patch: _collectedHeap is null");
        return nullptr;
    }
    // A G1CollectedHeap's vptr points 2 words (offset-to-top, RTTI) into the
    // G1CollectedHeap vtable symbol.
    void* g1_vtable = hp::find_symbol("libjvm", HP_VTABLE(G1CollectedHeap));
    void** vptr = *reinterpret_cast<void***>(heap_obj);
    if (!g1_vtable || vptr != static_cast<void**>(g1_vtable) + 2) {
        HP_ERR("hello-patch: heap is not a G1CollectedHeap (run with -XX:+UseG1GC); "
               "not patching");
        return nullptr;
    }
    return heap_obj;
}

// Call heap->name() the way a C++ virtual call does: load the object's vptr
// and call through the slot — here, the one that now holds our hook.  Returns
// nullptr if no slot of the live vtable points at replacement_name.
static const char* name_via_vtable(void* heap_obj) {
    void** vtable = *reinterpret_cast<void***>(heap_obj);
    for (int slot = 0; slot < g_patch.nslots_; slot++) {
        if (vtable[slot] == reinterpret_cast<void*>(replacement_name))
            return reinterpret_cast<name_fn_t>(vtable[slot])(heap_obj);
    }
    return nullptr;
}

static void JNICALL cb_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* /*env*/, jthread /*t*/) {
    void* heap_obj = resolve_g1_heap();
    if (!heap_obj) return;

    // HP_SLOT_ARGS with 'const' anchors the slot search to the const overload,
    // avoiding an accidental match if a non-const overload appears in a future JDK.
    if (!g_patch.apply(heap_obj, HP_SLOT_ARGS(G1CollectedHeap, name, const),
                       (void*)replacement_name)) {
        HP_ERR("hello-patch: InstanceVtablePatch for G1CollectedHeap::name() failed");
        return;
    }

    const char* result = name_via_vtable(heap_obj);
    HP_INFO("hello-patch: G1CollectedHeap::name() patched — heap->name() now returns '%s'",
            result ? result : "(hook not found in vtable)");
}

static void JNICALL cb_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*env*/) {
    if (g_patch.revert()) {
        HP_INFO("hello-patch: reverted after %ld name() calls", g_calls.load());
    }
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("hello-patch: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "hello-patch", cbs, {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    return JNI_OK;
}

// Same cleanup as VMDeath; revert() is a no-op once the vptr is restored.
JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    cb_vm_death(nullptr, nullptr);
}
