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
 *   We hand-build a VM_Operation subclass whose vtable matches what
 *   VMThread::execute() expects. The vtable layout (from __ZTV12VM_Operation):
 *     slot 0: offset-to-top / RTTI (skip)
 *     slot 1: typeinfo pointer (skip)
 *     slot 2: ~VM_Operation()  (destructor)
 *     slot 3: ~VM_Operation()  (deleting destructor)
 *     slot 4: doit_prologue()  → returns true (default)
 *     slot 5: doit()           → our callback
 *     slot 6: doit_epilogue()  → no-op (default)
 *     slot 7: type()           → returns VMOp_ForceSafepoint (6)
 *     slot 8: name()           → returns "ForceSafepoint"
 *     slot 9: allow_nested_vm_operations() → false
 *    slot 10: safepoint_required() → true (default for most ops)
 *    slot 11: is_cheap_allocated() → false
 *
 *   Rather than reconstructing the full vtable, we use VMThread's symbol
 *   directly: the real VM_ForceSafepoint class is in libjvm. We locate
 *   its vtable via Mach-O symbol scan and build an instance on the stack
 *   with our own vtable that has all slots pointing to stubs except doit().
 *
 *   Simpler approach: since VM_ForceSafepoint::doit() is empty (it just
 *   forces the safepoint itself), we use it as a template and call
 *   VMThread::execute() directly with a struct that has:
 *   - a manually constructed vtable pointer in slot 0
 *   - _calling_thread = nullptr (set by execute())
 *   This avoids any C++ ABI subtlety.
 *
 * Verified on: SapMachine 25 aarch64 macOS.
 */

#include "../hotpatch/hotpatch.h"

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
// Mode 1: VM_Operation hand-crafted vtable
//
// VM_Operation virtual method table layout (verified by inspecting
// __ZTV12VM_Operation via nm — the base class vtable in the binary):
//
//   vtable[0]  = offset-to-top (0)
//   vtable[1]  = RTTI pointer
//   vtable[2]  = ~VM_Operation (complete object destructor)
//   vtable[3]  = ~VM_Operation (deleting destructor)
//   vtable[4]  = doit_prologue() → returns true
//   vtable[5]  = doit()          ← PURE VIRTUAL in base, must provide
//   vtable[6]  = doit_epilogue() → no-op
//   vtable[7]  = type()          ← PURE VIRTUAL in base, must provide
//   vtable[8]  = name()          → returns type name string
//   vtable[9]  = allow_nested_vm_operations() → false
//   vtable[10] = safepoint_required()         → true  (most ops)
//   vtable[11] = is_cheap_allocated()         → false
//
// Our hand-built vtable only needs doit() and type().  For all other
// pure-virtual or overrideable slots we reuse the base class implementations
// from libjvm — found via the __ZTV12VM_Operation symbol.
// ---------------------------------------------------------------------------

// vtable for VM_ForceSafepoint:
HP_MANGLE(vm_force_safepoint_vtable, "_ZTV17VM_ForceSafepoint");
// vtable for VM_Operation:
HP_MANGLE(vm_operation_vtable, "_ZTV12VM_Operation");
// SafepointMechanism::_poll_page_armed_value:
HP_MANGLE(spm_poll_page_armed, "_ZN18SafepointMechanism22_poll_page_armed_valueE");
// SafepointMechanism::_poll_page_disarmed_value:
HP_MANGLE(spm_poll_page_disarmed, "_ZN18SafepointMechanism25_poll_page_disarmed_valueE");
// SafepointMechanism::_poll_word_armed_value:
HP_MANGLE(spm_poll_word_armed, "_ZN18SafepointMechanism22_poll_word_armed_valueE");
// SafepointMechanism::_poll_word_disarmed_value:
HP_MANGLE(spm_poll_word_disarmed, "_ZN18SafepointMechanism25_poll_word_disarmed_valueE");
// SafepointMechanism::_polling_page:
HP_MANGLE(spm_polling_page, "_ZN18SafepointMechanism13_polling_pageE");
// SafepointSynchronize::_state:
HP_MANGLE(sp_sync_state, "_ZN20SafepointSynchronize6_stateE");

#if SP_MODE == 1

// The doit() that actually runs at safepoint on the VMThread
static void my_doit_impl(void* self) {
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

// type() must return VMOp_ForceSafepoint = 6
// (enum order: Halt=0, SafepointALot=1, ThreadDump=2, PrintThreads=3,
//  FindDeadlocks=4, ClearICs=5, ForceSafepoint=6)
static int my_type_impl(void* self) {
    return 6; // VMOp_ForceSafepoint
}

// We build the VM_Operation instance layout:
//   [0] = vtable pointer  → points to our vtable
//   [8] = _calling_thread → nullptr (set by VMThread::execute before doit)
//
// Layout of VM_Operation (from vmOperation.hpp):
//   class VM_Operation : public StackObj {
//     Thread* _calling_thread;   // only field
//   };
// StackObj has no members. So the object is:
//   offset 0: vtable*
//   offset 8: _calling_thread (Thread*)
//
// Our vtable must have the right RTTI + all virtual slots.
// Strategy: copy the base __ZTV12VM_Operation vtable and patch slots 5 and 7.

struct MyVMOp {
    void** vtable_ptr;    // offset 0: C++ vptr
    void* calling_thread; // offset 8: _calling_thread
};

static void** g_base_vtable = nullptr; // __ZTV12VM_Operation + 2 (skip offset/rtti)
static void* g_my_vtable[20] = {};     // our patched copy
static MyVMOp g_my_op = {};

static bool build_vm_op() {
    // Use VM_ForceSafepoint's real vtable — it's a concrete class with all
    // virtual methods implemented. Its doit() is empty (the safepoint itself
    // IS the side effect). We then patch just doit() to add our logging.
    //
    // __ZTV17VM_ForceSafepoint: vtable symbol (points to offset-to-top).
    // Objects store a vptr to &vtable[2] (first function entry).
    void* raw = hp::find_symbol("libjvm", vm_force_safepoint_vtable);
    if (!raw) {
        // fall back to base class
        raw = hp::find_symbol("libjvm", vm_operation_vtable);
        fprintf(stderr, "safepoint_hijack: VM_ForceSafepoint vtable not found, using base\n");
    }
    if (!raw) {
        fprintf(stderr, "safepoint_hijack: no vtable found\n");
        return false;
    }
    fprintf(stderr, "safepoint_hijack: vtable raw @ %p\n", raw);

    // Skip offset-to-top (slot 0) and RTTI pointer (slot 1) → first function
    void** fn_start = (void**)((char*)raw + 2 * sizeof(void*));
    g_base_vtable = fn_start;

    // Copy enough slots — VM_Operation has ≤12 virtual methods
    memcpy(g_my_vtable, fn_start, 12 * sizeof(void*));

    // Dump the vtable to find the pure-virtual (null/purecall) slots
    fprintf(stderr, "safepoint_hijack: vtable function slots:\n");
    for (int i = 0; i < 12; i++) {
        fprintf(stderr, "  [%2d] = %p\n", i, fn_start[i]);
    }

    // Find the doit() slot: it's the first null (pure-virtual in base) or the
    // VM_ForceSafepoint doit (which is empty — an inlined no-op).
    // Cross-reference against the base vtable to find which slots were pure-virtual.
    void* base_raw = hp::find_symbol("libjvm", vm_operation_vtable);
    void** base_fn = base_raw ? (void**)((char*)base_raw + 2 * sizeof(void*)) : nullptr;

    if (base_fn) {
        fprintf(stderr, "safepoint_hijack: base vtable function slots:\n");
        for (int i = 0; i < 12; i++) {
            fprintf(stderr, "  base[%2d] = %p%s\n", i, base_fn[i],
                    (base_fn[i] == nullptr || base_fn[i] == (void*)-1) ? " (PURE)" : "");
        }
        // Identify pure-virtual slots in the base — these are what subclass overrides
        // Typical layout (confirmed empirically above):
        //   0: destructor (complete)
        //   1: destructor (deleting)
        //   2: doit_prologue   — has impl in base (returns true)
        //   3: doit            — PURE in base (null or __cxa_pure_virtual)
        //   4: doit_epilogue   — has impl in base (no-op)
        //   5: type()          — PURE in base
        //   6: name()          — has impl in base
        //   7: allow_nested_vm_operations — has impl
        //   8: safepoint_required         — has impl
        //   9: is_cheap_allocated         — has impl
        // In VM_ForceSafepoint, slots 3 and 5 are filled in.
        // We replace slot 3 (doit) with our logging version.
    }

    // Patch doit() at slot 3
    g_my_vtable[3] = (void*)my_doit_impl;
    // type() at slot 5 is already correct from VM_ForceSafepoint vtable (returns 6)
    // If we used the base, fill it in explicitly:
    if (base_fn && g_my_vtable[5] == base_fn[5]) {
        g_my_vtable[5] = (void*)my_type_impl;
    }

    // Build the operation object
    g_my_op.vtable_ptr = g_my_vtable;
    g_my_op.calling_thread = nullptr; // execute() sets this

    fprintf(stderr, "safepoint_hijack: VM_Operation built — vtable @ %p, doit=%p type=%p\n",
            g_my_vtable, g_my_vtable[3], g_my_vtable[5]);
    return true;
}

#endif // SP_MODE == 1

// ---------------------------------------------------------------------------
// Mode 2: swap armed/disarmed values
// ---------------------------------------------------------------------------

#if SP_MODE == 2

static uintptr_t g_saved_armed = 0;
static uintptr_t g_saved_disarmed = 0;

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
    fprintf(stderr, "safepoint_hijack: swap complete — safepoint polling inverted!\n");
}

static void restore_poll_values() {
    if (!g_poll_page_armed) return;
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
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
#if SP_MODE == 2
    restore_poll_values();
#endif
}
