#include "../../hotpatch/hotpatch.h"
#include <jni.h>
#include <jvmti.h>
#include <atomic>

static std::atomic<int> g_thread_count(0);

static jvmtiEnv* g_jvmti = nullptr;

static void JNICALL thread_start(jvmtiEnv* jvmti_env, JNIEnv* jni_env, jthread thread) {
    g_thread_count.fetch_add(1);
}

static void JNICALL thread_end(jvmtiEnv* jvmti_env, JNIEnv* jni_env, jthread thread) {
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);

    vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_0);
    if (!g_jvmti) {
        HP_ERR("handshake-spy: Failed to get JVMTI env");
        return 1;
    }

    jvmtiEventCallbacks callbacks = {};
    callbacks.ThreadStart = thread_start;
    callbacks.ThreadEnd = thread_end;

    g_jvmti->SetEventCallbacks(&callbacks, sizeof(callbacks));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_THREAD_START, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_THREAD_END, nullptr);

    HP_INFO("handshake-spy: Thread event tracing enabled");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    int count = g_thread_count.load();
    HP_INFO("handshake-spy statistics:");
    HP_INFO("  Threads started: %d", count);
}
