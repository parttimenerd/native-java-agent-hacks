/*
 * safepoint-logger: logs every JVM VM operation to stdout with name, duration, thread.
 *
 * Technique: hp::InlinePatch with bounce stub on VMThread::evaluate_operation().
 *   Symbol: __ZN8VMThread18evaluate_operationEP12VM_Operation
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
#include <stdint.h>
#include <atomic>

static constexpr int SLOT_VM_OP_NAME = 8;
static constexpr const char* EVAL_OP_SYM =
    "__ZN8VMThread18evaluate_operationEP12VM_Operation";

typedef const char* (*name_fn_t)(void*);
typedef void        (*eval_op_fn_t)(void* vmthread, void* op);

static hp::InlinePatch    g_patch;
static eval_op_fn_t       g_orig_eval_op = nullptr;
static std::atomic<bool>  g_patched{false};

// ─────────────────────────────────────────────────────────────────────────────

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

static __attribute__((noinline))
void replacement_eval_op(void* vmthread, void* op) {
    const char* nm = op_name(op);

    char tname[64] = "unknown";
    pthread_getname_np(pthread_self(), tname, sizeof(tname));

    uint64_t t0 = now_ns();
    g_orig_eval_op(vmthread, op);
    uint64_t t1 = now_ns();

    double ms = (double)(t1 - t0) / 1e6;
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "[safepoint] %s %.3fms thread=%s\n",
                     nm ? nm : "?", ms, tname);
    if (n > 0) write(STDOUT_FILENO, buf, (size_t)n);
}

// ─────────────────────────────────────────────────────────────────────────────

static bool patch_all() {
    if (!g_patch.apply("libjvm", EVAL_OP_SYM, (void*)replacement_eval_op,
                       /*with_bounce=*/true)) {
        HP_ERR("safepoint-logger: patch failed");
        return false;
    }
    g_orig_eval_op = (eval_op_fn_t)g_patch.orig_stub();
    g_patched = true;
    HP_INFO("safepoint-logger: patched evaluate_operation (stub @ %p)",
            g_patch.orig_stub());
    return true;
}

static void revert_all() {
    if (!g_patched.exchange(false)) return;
    g_orig_eval_op = nullptr;
    g_patch.revert();
    HP_INFO("safepoint-logger: patches reverted");
}

// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) { patch_all(); }
static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) { revert_all(); }

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    HP_INFO("safepoint-logger: loading (VM_Operation::name at vtable slot %d)",
            SLOT_VM_OP_NAME);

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
