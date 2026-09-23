/*
 * class-init-tracer — conservative class lifecycle observer.
 *
 * Honest scope: this agent does not hook `<clinit>` execution directly. Instead
 * it uses JVMTI class lifecycle events to count and timestamp class load/prepare
 * activity, exposing a compact summary to Java. This is a safe stepping stone
 * toward future class-init research without inventing unsupported trampolines.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "hotpatch/hotpatch.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <cstring>
#include <string>
#include <time.h>

static jvmtiEnv* g_jvmti = nullptr;
static std::atomic<uint64_t> g_loaded{0};
static std::atomic<uint64_t> g_prepared{0};
static std::atomic<uint64_t> g_first_prepare_ms{0};
static std::atomic<uint64_t> g_last_prepare_ms{0};

static uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void note_prepare_timestamp(uint64_t ts) {
    uint64_t expected = 0;
    g_first_prepare_ms.compare_exchange_strong(expected, ts, std::memory_order_relaxed);
    g_last_prepare_ms.store(ts, std::memory_order_relaxed);
}

static jstring JNICALL n_class_init_summary(JNIEnv* env, jclass) {
    uint64_t loaded = g_loaded.load(std::memory_order_relaxed);
    uint64_t prepared = g_prepared.load(std::memory_order_relaxed);
    uint64_t first = g_first_prepare_ms.load(std::memory_order_relaxed);
    uint64_t last = g_last_prepare_ms.load(std::memory_order_relaxed);
    uint64_t window = (first && last && last >= first) ? (last - first) : 0;

    std::string s = "loaded=" + std::to_string(loaded) + " prepared=" + std::to_string(prepared) +
                    " firstPrepareMs=" + std::to_string(first) +
                    " lastPrepareMs=" + std::to_string(last) +
                    " prepareWindowMs=" + std::to_string(window) + " mode=observe-only";
    return env->NewStringUTF(s.c_str());
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("classInitSummary"), const_cast<char*>("()Ljava/lang/String;"),
     (void*)n_class_init_summary},
};

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    jclass demo = env->FindClass("Demo");
    if (!demo) {
        env->ExceptionClear();
        HP_ERR("class-init-tracer: Demo class not found for RegisterNatives");
        return;
    }
    env->RegisterNatives(demo, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_class_load(jvmtiEnv*, JNIEnv*, jthread, jclass) {
    g_loaded.fetch_add(1, std::memory_order_relaxed);
}

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv*, jthread, jclass) {
    g_prepared.fetch_add(1, std::memory_order_relaxed);
    note_prepare_timestamp(now_ms());
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    HP_INFO("class-init-tracer: loaded=%llu prepared=%llu windowMs=%llu",
            (unsigned long long)g_loaded.load(std::memory_order_relaxed),
            (unsigned long long)g_prepared.load(std::memory_order_relaxed),
            (unsigned long long)(g_last_prepare_ms.load(std::memory_order_relaxed) -
                                 g_first_prepare_ms.load(std::memory_order_relaxed)));
    g_loaded.store(0, std::memory_order_relaxed);
    g_prepared.store(0, std::memory_order_relaxed);
    g_first_prepare_ms.store(0, std::memory_order_relaxed);
    g_last_prepare_ms.store(0, std::memory_order_relaxed);
}

extern "C" JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.ClassLoad = on_class_load;
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_LOAD, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
