#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "hotpatch/hotpatch.h"
#include "slots.h"

using doit_fn_t = void (*)(void* self);

static hp::AgentContext      g_ctx;
static doit_fn_t             g_orig = nullptr;
static std::atomic<uint64_t> g_calls{0};

static void replacement_doit(void* self) {
    uint64_t seq = g_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    std::fprintf(stderr,
                 "[heap-dumper-seam-probe] VM_HeapDumper::doit seq=%llu phase=before\n",
                 (unsigned long long)seq);
    g_orig(self);
    std::fprintf(stderr,
                 "[heap-dumper-seam-probe] VM_HeapDumper::doit seq=%llu phase=after\n",
                 (unsigned long long)seq);
}

static jlong JNICALL n_probe_calls(JNIEnv*, jclass) {
    return (jlong)g_calls.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("probeCalls"), const_cast<char*>("()J"), (void*)n_probe_calls },
};

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    jint rc = g_ctx.init(vm, options, "heap-dumper-seam-probe")
        .patch<doit_fn_t>(hp::slots::VM_HEAP_DUMPER_DOIT, replacement_doit)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("heap-dumper-seam-probe: patch reverted on VMDeath (calls=%llu)",
                    (unsigned long long)g_calls.load());
        })
        .commit();
    if (rc == JNI_OK) g_orig = (doit_fn_t)g_ctx.patches_[0].orig_fn;
    return rc;
}
