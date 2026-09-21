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

#include <jni.h>
#include <jvmti.h>

#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <atomic>
#include <cstring>
#include <unistd.h>
#include <cstdio>

using vmop_doit_fn_t = void (*)(void* self);

static hp::AgentContext g_ctx("gc-phase-tracer");
static jvmtiEnv* g_jvmti = nullptr;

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

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives)/sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
    HP_INFO("gc-phase-tracer: reverted on VMDeath (vmop_young=%llu vmop_full=%llu)",
            (unsigned long long)g_vmop_young_calls.load(std::memory_order_relaxed),
            (unsigned long long)g_vmop_full_calls.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti)
        return JNI_ERR;

    auto& p1 = g_ctx.patch_vtable<vmop_doit_fn_t>(
        VMOP_G1_COLLECT_FOR_ALLOC_DOIT.lib,
        VMOP_G1_COLLECT_FOR_ALLOC_DOIT.vtable_sym,
        VMOP_G1_COLLECT_FOR_ALLOC_DOIT.method_sym,
        replacement_collect_for_allocation_doit);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_collect_for_alloc = p1.orig;

    auto& p2 = g_ctx.patch_vtable<vmop_doit_fn_t>(
        VMOP_G1_COLLECT_FULL_DOIT.lib,
        VMOP_G1_COLLECT_FULL_DOIT.vtable_sym,
        VMOP_G1_COLLECT_FULL_DOIT.method_sym,
        replacement_collect_full_doit);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_collect_full = p2.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    return JNI_OK;
}
