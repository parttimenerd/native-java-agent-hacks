#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <cstdio>
#include <cstring>

using doit_fn_t = void (*)(void* self);

static jvmtiEnv*             g_jvmti = nullptr;
static hp::VtablePatch       g_patch;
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

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* env, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    env->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_patch.revert();
    HP_INFO("heap-dumper-seam-probe: patch reverted on VMDeath (calls=%llu)",
            (unsigned long long)g_calls.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("heap-dumper-seam-probe: no JVMTI env");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_patch.apply(hp::slots::VM_HEAP_DUMPER_DOIT, (void*)replacement_doit)) {
        HP_ERR("heap-dumper-seam-probe: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = (doit_fn_t)g_patch.orig_fn;
    HP_INFO("heap-dumper-seam-probe: patched VM_HeapDumper::doit");
    return JNI_OK;
}
