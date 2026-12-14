/*
 * safepoint_hijack: JVMTI agent with two safepoint capabilities.
 *
 * Three modes (set via -DSP_MODE=0/1/2):
 *
 *   Mode 0 — Observe: read SafepointMechanism static fields and
 *     SafepointSynchronize::_state to dump safepoint state at VMInit.
 *     No hooks, no patches — just reads.
 *
 *   Mode 1 — Trigger: call VMThread::execute() with a hand-built
 *     VM_ForceSafepoint-equivalent VM_Operation from a VMInit callback
 *     (which runs in _thread_in_vm, satisfying the execute() precondition).
 *     The VM_Operation's doit() logs that it ran at a safepoint and reads
 *     SafepointSynchronize::_state to confirm _synchronized.
 *
 *   Mode 2 — Arm/disarm swap: swap _poll_page_armed_value and
 *     _poll_page_disarmed_value. Every thread that subsequently polls
 *     now gets "safe" where it used to get "stop" and vice versa.
 *     On aarch64 with USE_POLL_BIT_ONLY, armed/disarmed are bit flags in the
 *     poll_word — swapping them inverts safepoint sensing globally.
 *     Survival: ~5 seconds; we restore on VMDeath.
 *
 * How triggering works (Mode 1):
 *   VMThread::execute(VM_Operation*) requires the caller to be a JavaThread
 *   in _thread_in_vm state. JVMTI VMInit callbacks already satisfy this:
 *   the JVM transitions the JavaThread to _thread_in_vm before firing VMInit.
 *
 *   Instead of reconstructing a VM_Operation vtable slot by slot, we copy the
 *   real VM_ForceSafepoint vtable (a concrete op with every slot valid) and
 *   override only its doit() slot with our logging version. doit() is located
 *   at runtime with find_vtable_slot() so the agent survives the slot drifting
 *   between JDK versions. See build_vm_op().
 *
 * Verified on: SapMachine 25 aarch64 macOS; OpenJDK 26 aarch64 macOS.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <stdint.h>
#include <pthread.h>

#ifndef SP_MODE
#define SP_MODE 1
#endif

// ---------------------------------------------------------------------------
// Global state
// ---------------------------------------------------------------------------

static jvmtiEnv* g_jvmti = nullptr;

// SafepointMechanism statics
static uintptr_t* g_poll_page_armed = nullptr;
static uintptr_t* g_poll_page_disarmed = nullptr;
static uintptr_t* g_poll_word_armed = nullptr;
static uintptr_t* g_poll_word_disarmed = nullptr;
static uintptr_t** g_polling_page = nullptr;

// SafepointSynchronize::_state
// enum SynchronizeState { _not_synchronized=0, _synchronizing=1, _synchronized=2 }
static volatile int* g_sp_state = nullptr;

static const char* sp_state_name(int s) {
    if (s == 0) return "_not_synchronized";
    if (s == 1) return "_synchronizing";
    if (s == 2) return "_synchronized";
    return "unknown";
}

// VMThread::execute function pointer type
// void VMThread::execute(VM_Operation* op)
typedef void (*vmthread_execute_fn)(void* /* VM_Operation* */);
static vmthread_execute_fn g_vmthread_execute = nullptr;

// ---------------------------------------------------------------------------
// Mode 1: trigger a safepoint via a hand-built VM_Operation
//
// Rather than reconstruct a full VM_Operation vtable slot by slot (the layout
// drifts between JDK versions), we copy VM_ForceSafepoint's real vtable — a
// concrete op whose every slot is valid — and override only the doit() slot,
// located at runtime with find_vtable_slot(). See build_vm_op() below.
// ---------------------------------------------------------------------------

// vtable for VM_ForceSafepoint:
HP_MANGLE(vm_force_safepoint_vtable, "__ZTV17VM_ForceSafepoint");
// SafepointMechanism::_poll_page_armed_value:
HP_MANGLE(spm_poll_page_armed, "__ZN18SafepointMechanism22_poll_page_armed_valueE");
// SafepointMechanism::_poll_page_disarmed_value:
HP_MANGLE(spm_poll_page_disarmed, "__ZN18SafepointMechanism25_poll_page_disarmed_valueE");
// SafepointMechanism::_poll_word_armed_value:
HP_MANGLE(spm_poll_word_armed, "__ZN18SafepointMechanism22_poll_word_armed_valueE");
// SafepointMechanism::_poll_word_disarmed_value:
HP_MANGLE(spm_poll_word_disarmed, "__ZN18SafepointMechanism25_poll_word_disarmed_valueE");
// SafepointMechanism::_polling_page:
HP_MANGLE(spm_polling_page, "__ZN18SafepointMechanism13_polling_pageE");
// SafepointSynchronize::_state:
HP_MANGLE(sp_sync_state, "__ZN20SafepointSynchronize6_stateE");

#if SP_MODE == 1

// The doit() that actually runs at safepoint on the VMThread. Replaces
// VM_ForceSafepoint::doit() (an empty method — the safepoint itself is the
// side effect) so we can log that we reached the safepointed VMThread.
static void my_doit_impl(void* /*self*/) {
    fprintf(stderr, "safepoint_hijack: doit() running on VMThread!\n");
    if (g_sp_state) {
        int s = *g_sp_state;
        fprintf(stderr, "safepoint_hijack:   SafepointSynchronize::_state = %d (%s)\n", s,
                sp_state_name(s));
    }
    if (g_poll_page_armed) {
        fprintf(stderr, "safepoint_hijack:   poll_page_armed    = 0x%llx\n",
                (unsigned long long)*g_poll_page_armed);
        fprintf(stderr, "safepoint_hijack:   poll_page_disarmed = 0x%llx\n",
                (unsigned long long)*g_poll_page_disarmed);
    }
    if (g_poll_word_armed) {
        fprintf(stderr, "safepoint_hijack:   poll_word_armed    = 0x%llx\n",
                (unsigned long long)*g_poll_word_armed);
        fprintf(stderr, "safepoint_hijack:   poll_word_disarmed = 0x%llx\n",
                (unsigned long long)*g_poll_word_disarmed);
    }
    fprintf(stderr, "safepoint_hijack: doit() complete — all Java threads stopped.\n");
}

// The VM_Operation we hand to VMThread::execute() has the HotSpot layout:
//   class VM_Operation : public StackObj { Thread* _calling_thread; };
// StackObj adds no fields, so:
//   offset 0: vtable*            → our copy of VM_ForceSafepoint's vtable
//   offset 8: _calling_thread    → nullptr (execute() fills it in)
struct MyVMOp {
    void** vtable_ptr;    // offset 0: C++ vptr
    void* calling_thread; // offset 8: _calling_thread
};

static void* g_my_vtable[20] = {}; // our copy of VM_ForceSafepoint's vtable
static MyVMOp g_my_op = {};

static bool build_vm_op() {
    // VM_ForceSafepoint is concrete — every virtual slot (type(), name(),
    // doit(), …) is already filled in. Copy its vtable and replace only the
    // doit() slot with our logging version; every other slot keeps the real
    // JVM implementation, so the object behaves like a genuine ForceSafepoint.
    //
    // The vtable symbol points at the offset-to-top word; objects point their
    // vptr at &vtable[2] (past offset-to-top + RTTI), so fn_start is +2.
    void* raw = hp::find_symbol("libjvm", vm_force_safepoint_vtable);
    if (!raw) {
        fprintf(stderr, "safepoint_hijack: VM_ForceSafepoint vtable not found\n");
        return false;
    }
    void** fn_start = (void**)raw + 2;
    memcpy(g_my_vtable, fn_start, sizeof(g_my_vtable));

    // Locate doit() by scanning the vtable, not a hard-coded slot number: on
    // SapMachine 25 VM_ForceSafepoint declares its own doit(), while on newer
    // builds the slot is inherited (from VM_EmptyOperation / VM_Operation).
    // Try each known provider in turn; bail safely if none matches.
    // doit() is a verified nullary, single-overload method — the _ARGS form is
    // used (with an empty argument anchor) so the signature is explicit.
    int doit_slot = hp::find_vtable_slot(HP_SLOT_ARGS(VM_ForceSafepoint, doit, ), 20);
    if (doit_slot < 0)
        doit_slot = hp::find_vtable_slot(
            HP_SLOT_INHERITED_ARGS(VM_ForceSafepoint, VM_EmptyOperation, doit, ), 20);
    if (doit_slot < 0)
        doit_slot = hp::find_vtable_slot(
            HP_SLOT_INHERITED_ARGS(VM_ForceSafepoint, VM_Operation, doit, ), 20);
    // Newer JDKs (SapMachine 27 x86_64) fold VM_ForceSafepoint's empty doit()
    // into an identical-code alias whose symbol name is another function's, so
    // no name above matches. Every VM_Operation subclass shares one vtable
    // layout, so borrow the slot index from any sibling op with a distinctly
    // named doit() of its own.
    if (doit_slot < 0) {
        doit_slot = hp::find_vtable_slot(HP_SLOT_ARGS(VM_PrintThreads, doit, ), 20);
        if (doit_slot >= 0)
            fprintf(stderr, "safepoint_hijack: doit() slot %d borrowed from VM_PrintThreads\n",
                    doit_slot);
    }
    if (doit_slot < 0) doit_slot = hp::find_vtable_slot(HP_SLOT_ARGS(VM_ThreadDump, doit, ), 20);
    if (doit_slot < 0) {
        fprintf(stderr, "safepoint_hijack: could not locate doit() slot — not triggering\n");
        return false;
    }

    g_my_vtable[doit_slot] = (void*)my_doit_impl;
    g_my_op.vtable_ptr = g_my_vtable;
    g_my_op.calling_thread = nullptr; // execute() sets this

    fprintf(stderr, "safepoint_hijack: VM_Operation built — doit() at slot %d → %p\n", doit_slot,
            (void*)my_doit_impl);
    return true;
}

#endif // SP_MODE == 1

// ---------------------------------------------------------------------------
// Mode 2: swap armed/disarmed values
// ---------------------------------------------------------------------------

#if SP_MODE == 2

static uintptr_t g_saved_armed = 0;
static uintptr_t g_saved_disarmed = 0;
// True only between a successful swap and its restore, so restore is
// idempotent (VMInit, VMDeath and Agent_OnUnload all call it) and never writes
// the zero-initialised saved values back if the swap never happened.
static std::atomic<bool> g_swapped{false};

static void swap_poll_values() {
    if (!g_poll_page_armed || !g_poll_page_disarmed) {
        fprintf(stderr, "safepoint_hijack: poll_page symbols not found, cannot swap\n");
        return;
    }
    g_saved_armed = *g_poll_page_armed;
    g_saved_disarmed = *g_poll_page_disarmed;
    fprintf(stderr, "safepoint_hijack: MODE 2 — swapping poll_page values:\n");
    fprintf(stderr, "  armed    was 0x%llx → now 0x%llx\n", (unsigned long long)g_saved_armed,
            (unsigned long long)g_saved_disarmed);
    fprintf(stderr, "  disarmed was 0x%llx → now 0x%llx\n", (unsigned long long)g_saved_disarmed,
            (unsigned long long)g_saved_armed);
    *g_poll_page_armed = g_saved_disarmed;
    *g_poll_page_disarmed = g_saved_armed;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    g_swapped.store(true);
    fprintf(stderr, "safepoint_hijack: swap complete — safepoint polling inverted!\n");
}

static void restore_poll_values() {
    if (!g_swapped.exchange(false)) return;
    *g_poll_page_armed = g_saved_armed;
    *g_poll_page_disarmed = g_saved_disarmed;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    fprintf(stderr, "safepoint_hijack: MODE 2 — poll values restored\n");
}

#endif // SP_MODE == 2

// ---------------------------------------------------------------------------
// Symbol loading (all modes)
// ---------------------------------------------------------------------------

static void load_symbols() {
    // SafepointMechanism static fields — in __DATA (writable, no mprotect needed)
    g_poll_page_armed = (uintptr_t*)hp::find_symbol("libjvm", spm_poll_page_armed);
    g_poll_page_disarmed = (uintptr_t*)hp::find_symbol("libjvm", spm_poll_page_disarmed);
    g_poll_word_armed = (uintptr_t*)hp::find_symbol("libjvm", spm_poll_word_armed);
    g_poll_word_disarmed = (uintptr_t*)hp::find_symbol("libjvm", spm_poll_word_disarmed);
    g_polling_page = (uintptr_t**)hp::find_symbol("libjvm", spm_polling_page);

    // SafepointSynchronize::_state
    g_sp_state = (volatile int*)hp::find_symbol("libjvm", sp_sync_state);

    // VMThread::execute
    g_vmthread_execute =
        (vmthread_execute_fn)hp::find_fn_by_demangled(HP_FN_ARGS(VMThread, execute, VM_Operation*));

    fprintf(stderr, "safepoint_hijack: symbols loaded:\n");
    fprintf(stderr, "  poll_page_armed    @ %p = 0x%llx\n", g_poll_page_armed,
            g_poll_page_armed ? (unsigned long long)*g_poll_page_armed : 0ULL);
    fprintf(stderr, "  poll_page_disarmed @ %p = 0x%llx\n", g_poll_page_disarmed,
            g_poll_page_disarmed ? (unsigned long long)*g_poll_page_disarmed : 0ULL);
    fprintf(stderr, "  poll_word_armed    @ %p = 0x%llx\n", g_poll_word_armed,
            g_poll_word_armed ? (unsigned long long)*g_poll_word_armed : 0ULL);
    fprintf(stderr, "  poll_word_disarmed @ %p = 0x%llx\n", g_poll_word_disarmed,
            g_poll_word_disarmed ? (unsigned long long)*g_poll_word_disarmed : 0ULL);
    fprintf(stderr, "  polling_page       @ %p → %p\n", g_polling_page,
            g_polling_page ? (void*)*g_polling_page : nullptr);
    fprintf(stderr, "  _state             @ %p = %d (%s)\n", g_sp_state,
            g_sp_state ? *g_sp_state : -1, g_sp_state ? sp_state_name(*g_sp_state) : "?");
    fprintf(stderr, "  VMThread::execute  @ %p\n", (void*)g_vmthread_execute);
}

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------

static void JNICALL cb_vm_init(jvmtiEnv* jvmti, JNIEnv* env, jthread thread) {
    fprintf(stderr, "safepoint_hijack: VMInit (pid=%d, mode=%d)\n", (int)getpid(), SP_MODE);
    load_symbols();

#if SP_MODE == 0
    fprintf(stderr, "safepoint_hijack: MODE 0 — observation only, no patching\n");
#endif

#if SP_MODE == 1
    // Build and execute a VM_ForceSafepoint-equivalent operation.
    // This callback runs in _thread_in_vm, which is exactly what
    // VMThread::execute() requires from the calling JavaThread.
    if (!g_vmthread_execute) {
        fprintf(stderr, "safepoint_hijack: VMThread::execute not found, cannot trigger\n");
        return;
    }
    if (!build_vm_op()) {
        fprintf(stderr, "safepoint_hijack: failed to build VM_Operation\n");
        return;
    }
    fprintf(stderr, "safepoint_hijack: calling VMThread::execute — triggering safepoint...\n");
    g_vmthread_execute(&g_my_op);
    fprintf(stderr, "safepoint_hijack: VMThread::execute returned — safepoint complete\n");
    if (g_sp_state) {
        fprintf(stderr, "safepoint_hijack: _state after safepoint = %d (%s)\n", *g_sp_state,
                sp_state_name(*g_sp_state));
    }
#endif

#if SP_MODE == 2
    swap_poll_values();
    // Give the JVM a moment to propagate the chaos, then restore.
    // 3 seconds is enough to see the effect without crashing.
    fprintf(stderr, "safepoint_hijack: sleeping 3s with inverted safepoint polling...\n");
    sleep(3);
    restore_poll_values();
    fprintf(stderr, "safepoint_hijack: restored — JVM should survive\n");
#endif
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
#if SP_MODE == 2
    restore_poll_values();
#endif
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    fprintf(stderr, "safepoint_hijack: Agent_OnLoad (pid=%d, mode=%d)\n", (int)getpid(), SP_MODE);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        fprintf(stderr, "safepoint_hijack: GetEnv failed\n");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs = {};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(g_jvmti, "safepoint_hijack", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
#if SP_MODE == 2
    restore_poll_values();
#endif
}
