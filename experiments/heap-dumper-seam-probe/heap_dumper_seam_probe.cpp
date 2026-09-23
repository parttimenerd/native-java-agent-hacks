#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

using doit_fn_t = void (*)(void* self);

static hp::AgentContext g_ctx("heap-dumper-seam-probe");
static doit_fn_t g_orig = nullptr;
static std::atomic<uint64_t> g_calls{0};
static jvmtiEnv* g_jvmti = nullptr;

static void replacement_doit(void* self) {
    uint64_t seq = g_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    std::fprintf(stderr, "[heap-dumper-seam-probe] VM_HeapDumper::doit seq=%llu phase=before\n",
                 (unsigned long long)seq);
    g_orig(self);
    std::fprintf(stderr, "[heap-dumper-seam-probe] VM_HeapDumper::doit seq=%llu phase=after\n",
                 (unsigned long long)seq);
}

static jlong JNICALL n_probe_calls(JNIEnv*, jclass) {
    return (jlong)g_calls.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("probeCalls"), const_cast<char*>("()J"), (void*)n_probe_calls},
};

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
    HP_INFO("heap-dumper-seam-probe: patch reverted on VMDeath (calls=%llu)",
            (unsigned long long)g_calls.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& p = g_ctx.patch_vtable<doit_fn_t>(VM_HEAP_DUMPER_DOIT.lib, VM_HEAP_DUMPER_DOIT.vtable_sym,
                                            VM_HEAP_DUMPER_DOIT.method_sym, replacement_doit);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
