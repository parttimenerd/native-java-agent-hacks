/*
 * safepoint-logger: logs every JVM VM operation to stdout with name, duration, thread.
 *
 * Technique: 16-byte inline trampoline on VMThread::evaluate_operation().
 *   Symbol: __ZN8VMThread18evaluate_operationEP12VM_Operation
 *   The replacement records time before/after, calls the original via a
 *   bounce stub in a vm_allocate(RX) page, then write()s a line to stdout (async-signal-safe).
 *
 * Call chain:
 *   libjvm::evaluate_operation:
 *     [16-byte tramp] ldr x9,#8 / br x9 / .quad replacement_eval_op
 *       → replacement_eval_op  (in agent .dylib)
 *           → g_orig_stub  (in vm_allocate page):
 *                [original 16 saved bytes]
 *                [ldr x9,#8 / br x9 / .quad (fn+16)]  — resume in libjvm
 *
 * Output: [safepoint] VM_G1CollectForAllocation 4.2ms thread=main
 *
 * VM_Operation::name() is at vtable slot 8 on SapMachine 25 aarch64.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <cstring>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <pthread.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <stdint.h>
#include <atomic>

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

// VM_Operation::name() vtable slot on SapMachine 25 aarch64 (confirmed at runtime)
static constexpr int SLOT_VM_OP_NAME = 8;

// Symbol for the function we patch
static constexpr const char* EVAL_OP_SYM = "__ZN8VMThread18evaluate_operationEP12VM_Operation";

// ---------------------------------------------------------------------------
// Globals
// ---------------------------------------------------------------------------

typedef const char* (*name_fn_t)(void*);
typedef void        (*eval_op_fn_t)(void* vmthread, void* op);

static void*              g_target_fn       = nullptr;  // address of evaluate_operation in libjvm
static uint8_t            g_orig_bytes[16]  = {};       // saved first 16 bytes of evaluate_operation
static void*              g_orig_stub       = nullptr;  // MAP_JIT bounce stub: orig_bytes + b back
static std::atomic<bool>  g_patched{false};

// Called via the bounce stub (see write_orig_stub below)
static eval_op_fn_t g_orig_eval_op = nullptr;  // points to g_orig_stub after install

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static uint64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static const char* op_name(void* op) {
    if (!op) return "null";
    void** vtable = *(void***)op;
    if (!vtable) return "?";
    name_fn_t fn = (name_fn_t)vtable[SLOT_VM_OP_NAME];
    return fn ? fn(op) : "?";
}

// ---------------------------------------------------------------------------
// Replacement function — called instead of evaluate_operation
// ---------------------------------------------------------------------------

static __attribute__((noinline))
void replacement_eval_op(void* vmthread, void* op) {
    const char* nm = op_name(op);

    char tname[64] = "unknown";
    pthread_getname_np(pthread_self(), tname, sizeof(tname));

    uint64_t t0 = now_ns();
    g_orig_eval_op(vmthread, op);   // call original via bounce stub
    uint64_t t1 = now_ns();

    double ms = (double)(t1 - t0) / 1e6;

    char buf[256];
    int n = snprintf(buf, sizeof(buf), "[safepoint] %s %.3fms thread=%s\n",
                     nm ? nm : "?", ms, tname);
    if (n > 0) write(STDOUT_FILENO, buf, (size_t)n);
}

// ---------------------------------------------------------------------------
// MAP_JIT bounce stub builder
//
// Layout of the 32-byte MAP_JIT page region (at address S):
//
//   [+0 ..+15]  original 16 bytes of evaluate_operation  (4 instructions)
//   [+16..+19]  ldr x9, #8          (0x58000049)
//   [+20..+23]  br  x9              (0xD61F0120)
//   [+24..+31]  .quad (target_fn + 16)  — address to resume in libjvm
//
// g_orig_eval_op is set to S, so calling g_orig_eval_op(vmthread, op):
//   1. Executes the original 16 bytes (which in the real function did
//      something before our trampoline overwrote them).
//   2. Falls through to ldr/br which jumps back to libjvm::evaluate_operation+16.
// ---------------------------------------------------------------------------

static bool write_orig_stub(void* page, const uint8_t* saved16, void* fn_plus_16) {
    mach_port_t task = mach_task_self();

    // Make page writable first
    kern_return_t kr = vm_protect(task, (vm_address_t)page, 4096, false,
                                  VM_PROT_READ | VM_PROT_WRITE);
    if (kr != KERN_SUCCESS) {
        HP_ERR("safepoint-logger: write_orig_stub vm_protect(RW) failed: %d", kr);
        return false;
    }

    // Copy original 16 bytes
    memcpy((uint8_t*)page,      saved16, 16);

    // ldr x9, #8
    uint32_t ldr_x9 = 0x58000049u;
    memcpy((uint8_t*)page + 16, &ldr_x9, 4);

    // br x9
    uint32_t br_x9 = 0xD61F0120u;
    memcpy((uint8_t*)page + 20, &br_x9, 4);

    // .quad fn_plus_16
    uint64_t target = (uint64_t)fn_plus_16;
    memcpy((uint8_t*)page + 24, &target, 8);

    __builtin___clear_cache(page, (char*)page + 32);

    // Restore to read+execute
    kr = vm_protect(task, (vm_address_t)page, 4096, false,
                    VM_PROT_READ | VM_PROT_EXECUTE);
    if (kr != KERN_SUCCESS) {
        HP_ERR("safepoint-logger: write_orig_stub vm_protect(RX) failed: %d", kr);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Inline trampoline builder: write into libjvm __TEXT
//
// At fn:
//   [+0]  ldr x9, #8       0x58000049
//   [+4]  br  x9           0xD61F0120
//   [+8]  .quad <replacement>
// ---------------------------------------------------------------------------

static bool install_inline_tramp(void* fn, void* replacement, uint8_t* saved16) {
    if (!hp::make_writable(fn, 16)) return false;

    memcpy(saved16, fn, 16);

    uint8_t stub[16];
    uint32_t ldr_x9 = 0x58000049u;
    uint32_t br_x9  = 0xD61F0120u;
    uint64_t target = (uint64_t)replacement;
    memcpy(stub + 0, &ldr_x9, 4);
    memcpy(stub + 4, &br_x9,  4);
    memcpy(stub + 8, &target, 8);
    memcpy(fn, stub, 16);

    __builtin___clear_cache(fn, (char*)fn + 16);
    hp::restore_protection(fn, 16, VM_PROT_READ | VM_PROT_EXECUTE);
    return true;
}

static void restore_fn(void* fn, const uint8_t* saved16) {
    if (!fn) return;
    if (!hp::make_writable(fn, 16)) return;
    memcpy(fn, saved16, 16);
    __builtin___clear_cache(fn, (char*)fn + 16);
    hp::restore_protection(fn, 16, VM_PROT_READ | VM_PROT_EXECUTE);
}

// ---------------------------------------------------------------------------
// Patch / unpatch
// ---------------------------------------------------------------------------

static bool patch_all() {
    g_target_fn = hp::find_symbol("libjvm", EVAL_OP_SYM);
    if (!g_target_fn) {
        HP_ERR("safepoint-logger: could not find %s in libjvm", EVAL_OP_SYM);
        return false;
    }
    HP_DBG("safepoint-logger: evaluate_operation @ %p", g_target_fn);

    // Allocate an executable page for the bounce stub via vm_allocate
    {
        mach_port_t task = mach_task_self();
        vm_address_t addr = 0;
        kern_return_t kr = vm_allocate(task, &addr, 4096, VM_FLAGS_ANYWHERE);
        if (kr != KERN_SUCCESS) {
            HP_ERR("safepoint-logger: vm_allocate for orig stub failed: %d", kr);
            return false;
        }
        g_orig_stub = (void*)addr;
    }

    // Save 16 bytes and patch the inline trampoline into libjvm
    if (!install_inline_tramp(g_target_fn, (void*)replacement_eval_op, g_orig_bytes)) {
        HP_ERR("safepoint-logger: install_inline_tramp failed");
        munmap(g_orig_stub, 4096);
        g_orig_stub = nullptr;
        return false;
    }

    // Write bounce stub: original 16 bytes + branch to fn+16
    write_orig_stub(g_orig_stub, g_orig_bytes, (char*)g_target_fn + 16);

    g_orig_eval_op = (eval_op_fn_t)g_orig_stub;
    g_patched = true;

    HP_INFO("safepoint-logger: patched evaluate_operation (stub @ %p)", g_orig_stub);
    return true;
}

static void revert_all() {
    if (!g_patched.exchange(false)) return;

    restore_fn(g_target_fn, g_orig_bytes);
    g_orig_eval_op = nullptr;

    if (g_orig_stub) {
        vm_deallocate(mach_task_self(), (vm_address_t)g_orig_stub, 4096);
        g_orig_stub = nullptr;
    }

    HP_INFO("safepoint-logger: patches reverted");
}

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    patch_all();
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    revert_all();
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    HP_INFO("safepoint-logger: loading (VM_Operation::name at vtable slot %d)", SLOT_VM_OP_NAME);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("safepoint-logger: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = on_vm_init;
    cbs.VMDeath = on_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
