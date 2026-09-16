/*
 * gc-phase-tracer — count and audit key G1 young/full GC entry points.
 *
 * Sanctioned technique only: patch shared G1/VM-op C++ dispatch slots using
 * hp::InstanceVtablePatch and hp::VtablePatch. The replacements increment
 * atomic counters, emit a tiny audit line, then forward to the original.
 *
 * Covered entry points:
 *   - VM_G1CollectForAllocation::doit()
 *   - VM_G1CollectFull::doit()
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🎓 Educational tracer
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <cstring>
#include <unistd.h>
#include <cstdio>

using vmop_doit_fn_t = void (*)(void* self);

static jvmtiEnv* g_jvmti = nullptr;
static hp::VtablePatch g_collect_for_alloc_patch;
static hp::VtablePatch g_collect_full_patch;

static vmop_doit_fn_t g_orig_collect_for_alloc = nullptr;
static vmop_doit_fn_t g_orig_collect_full = nullptr;

static std::atomic<uint64_t> g_vmop_young_calls{0};
static std::atomic<uint64_t> g_vmop_full_calls{0};

static void audit_line(const char* msg, uint64_t seq, long long extra) {
    char buf[256];
    int n = std::snprintf(buf, sizeof(buf),
                          "[gc-phase-tracer] %s seq=%llu extra=%lld\n",
                          msg,
                          (unsigned long long)seq,
                          extra);
    if (n > 0) write(STDERR_FILENO, buf, (size_t)n);
}

static void replacement_collect_for_allocation_doit(void* self) {
    uint64_t seq = g_vmop_young_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    audit_line("VM_G1CollectForAllocation::doit", seq, 0);
    g_orig_collect_for_alloc(self);
}

static void replacement_collect_full_doit(void* self) {
    uint64_t seq = g_vmop_full_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    audit_line("VM_G1CollectFull::doit", seq, 0);
    g_orig_collect_full(self);
}

static jlong JNICALL n_vmop_young_calls(JNIEnv*, jclass) {
    return (jlong)g_vmop_young_calls.load(std::memory_order_relaxed);
}

static jlong JNICALL n_vmop_full_calls(JNIEnv*, jclass) {
    return (jlong)g_vmop_full_calls.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("vmopYoungCalls"), const_cast<char*>("()J"), (void*)n_vmop_young_calls },
    { const_cast<char*>("vmopFullCalls"), const_cast<char*>("()J"), (void*)n_vmop_full_calls },
};

static bool install_patches() {
    if (!g_collect_for_alloc_patch.apply(hp::slots::VMOP_G1_COLLECT_FOR_ALLOC_DOIT,
                                         (void*)replacement_collect_for_allocation_doit) ||
        !g_collect_full_patch.apply(hp::slots::VMOP_G1_COLLECT_FULL_DOIT,
                                    (void*)replacement_collect_full_doit)) {
        HP_ERR("gc-phase-tracer: failed to patch VM-op slots");
        g_collect_for_alloc_patch.revert();
        g_collect_full_patch.revert();
        return false;
    }

    g_orig_collect_for_alloc = (vmop_doit_fn_t)g_collect_for_alloc_patch.orig_fn;
    g_orig_collect_full = (vmop_doit_fn_t)g_collect_full_patch.orig_fn;
    HP_INFO("gc-phase-tracer: installed VM-op tracer patches");
    return true;
}

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
        return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    install_patches();
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_collect_for_alloc_patch.revert();
    g_collect_full_patch.revert();
    HP_INFO("gc-phase-tracer: reverted on VMDeath (vmop_young=%llu vmop_full=%llu)",
            (unsigned long long)g_vmop_young_calls.load(std::memory_order_relaxed),
            (unsigned long long)g_vmop_full_calls.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("gc-phase-tracer: no JVMTI env");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.ClassPrepare = on_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    return JNI_OK;
}