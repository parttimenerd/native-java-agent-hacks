#include "../../hotpatch/hotpatch.h"
#include <jni.h>
#include <jvmti.h>
#include <atomic>

static std::atomic<int> g_class_count(0);

static jvmtiEnv* g_jvmti = nullptr;

static void JNICALL class_load(jvmtiEnv* jvmti_env, JNIEnv* jni_env, jthread thread, jclass klass) {
    g_class_count.fetch_add(1);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);

    vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_0);
    if (!g_jvmti) {
        HP_ERR("class-spy: Failed to get JVMTI env");
        return 1;
    }

    jvmtiEventCallbacks callbacks = {};
    callbacks.ClassLoad = class_load;

    g_jvmti->SetEventCallbacks(&callbacks, sizeof(callbacks));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_LOAD, nullptr);

    HP_INFO("class-spy: Class loading tracing enabled");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    int count = g_class_count.load();
    HP_INFO("class-spy statistics:");
    HP_INFO("  Classes loaded: %d", count);
}
