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
#include "slots.h"

#include <atomic>
#include <cstring>
#include <unistd.h>
#include <cstdio>

using vmop_doit_fn_t = void (*)(void* self);

static hp::AgentContext g_ctx;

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

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    jint rc = g_ctx.init(vm, options, "gc-phase-tracer")
        .patch<vmop_doit_fn_t>(hp::slots::VMOP_G1_COLLECT_FOR_ALLOC_DOIT,
                                replacement_collect_for_allocation_doit)
        .patch<vmop_doit_fn_t>(hp::slots::VMOP_G1_COLLECT_FULL_DOIT,
                                replacement_collect_full_doit)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("gc-phase-tracer: reverted on VMDeath (vmop_young=%llu vmop_full=%llu)",
                    (unsigned long long)g_vmop_young_calls.load(std::memory_order_relaxed),
                    (unsigned long long)g_vmop_full_calls.load(std::memory_order_relaxed));
        })
        .commit();
    if (rc == JNI_OK) {
        g_orig_collect_for_alloc = (vmop_doit_fn_t)g_ctx.patches_[0].orig_fn;
        g_orig_collect_full      = (vmop_doit_fn_t)g_ctx.patches_[1].orig_fn;
    }
    return rc;
}
