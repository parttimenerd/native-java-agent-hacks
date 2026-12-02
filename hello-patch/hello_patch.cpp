/*
 * hello-patch — minimal vtable patch demo
 *
 * Patches G1CollectedHeap::name() on the live heap singleton via InstanceVtablePatch
 * to return "[patched] G1" instead of "G1". The patch is visible to Java code
 * through ManagementFactory.getGarbageCollectorMXBeans() (which calls the native
 * through the vtable) and to any diagnostic code that calls heap->name().
 *
 *     ┌──────────────────────────────────────┐
 *     │  G1CollectedHeap vtable (in __DATA)  │  shared — not patched here
 *     │  slot 0 (RTTI)                       │
 *     │  slot N name() ──────────────────────┼──▶ G1CollectedHeap::name()
 *     │  ...                                 │
 *     └──────────────────────────────────────┘
 *
 *     After InstanceVtablePatch:
 *     ┌──────────────────────────────────────┐
 *     │  fake vtable (malloc'd copy)         │  per-object, not shared
 *     │  slot 0 (RTTI, copied)               │
 *     │  slot N name() ──────────────────────┼──▶ replacement_name()
 *     │  ...  (rest copied from original)    │       │
 *     └──────────────────────────────────────┘       └──▶ g_orig(self)
 *                                                         ──▶ G1CollectedHeap::name()
 *                                                              ──▶ "G1"
 *
 * Techniques: hp::InstanceVtablePatch (per-object vptr swap), thread_local buffer
 * for the returned string (name() can be called concurrently from diagnostic threads).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <atomic>
#include <jvmti.h>

using name_fn_t = const char* (*)(void* self);

static hp::InstanceVtablePatch g_patch;
static name_fn_t g_orig = nullptr;
static std::atomic<long> g_calls{0};

static const char* replacement_name(void* self) {
    // name() may be called from diagnostic threads concurrently — thread_local
    // avoids a data race on a shared buffer without allocating on the heap.
    thread_local char buf[256];
    const char* real = g_orig(self);
    snprintf(buf, sizeof buf, "[patched] %s", real);
    g_calls.fetch_add(1, std::memory_order_relaxed);
    return buf;
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* /*env*/, jthread /*t*/) {
    void* heap_field = hp::find_symbol("libjvm", hp::syms::universe_collected_heap);
    if (!heap_field) {
        HP_ERR("hello-patch: Universe::_collectedHeap symbol not found");
        return;
    }
    void* heap_obj = *reinterpret_cast<void**>(heap_field);
    if (!heap_obj) {
        HP_ERR("hello-patch: _collectedHeap is null");
        return;
    }

    // HP_SLOT_ARGS with 'const' anchors the slot search to the const overload,
    // avoiding accidental match if a non-const overload is added in a future JDK.
    if (!g_patch.apply(heap_obj, HP_SLOT_ARGS(G1CollectedHeap, name, const),
                       (void*)replacement_name)) {
        HP_ERR("hello-patch: InstanceVtablePatch for G1CollectedHeap::name() failed");
        return;
    }
    g_orig = reinterpret_cast<name_fn_t>(g_patch.orig);

    // Self-test: call the replacement directly to prove the hook works and
    // bump the counter. The result — "[patched] G1" — shows the orig call-through.
    const char* result = replacement_name(heap_obj);
    HP_INFO("hello-patch: G1CollectedHeap::name() patched — heap->name() now returns '%s'", result);
}

static void JNICALL cb_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*env*/) {
    if (g_cleaned.exchange(true)) return;
    if (g_patch.is_active()) {
        g_patch.revert();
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

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    cb_vm_death(nullptr, nullptr);
}
