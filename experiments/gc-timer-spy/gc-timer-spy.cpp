#include "../../hotpatch/hotpatch.h"
#include <jni.h>
#include <jvmti.h>
#include <atomic>
#include <cstdio>

static std::atomic<int> g_gc_count(0);

static jvmtiEnv* g_jvmti = nullptr;

// We'll use JVMTI GC events instead of vtable patching for more reliability
static void JNICALL gc_start(jvmtiEnv* jvmti_env) {
    HP_INFO("GC START");
}

static void JNICALL gc_finish(jvmtiEnv* jvmti_env) {
    g_gc_count.fetch_add(1);
    HP_INFO("GC END (#%d)", g_gc_count.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);

    // Use JVMTI to hook GC events
    vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_0);
    if (!g_jvmti) {
        HP_ERR("gc-timer-spy: Failed to get JVMTI env");
        return 1;
    }

    jvmtiEventCallbacks callbacks = {};
    callbacks.GarbageCollectionStart = gc_start;
    callbacks.GarbageCollectionFinish = gc_finish;

    g_jvmti->SetEventCallbacks(&callbacks, sizeof(callbacks));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_GARBAGE_COLLECTION_START, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_GARBAGE_COLLECTION_FINISH, nullptr);

    HP_INFO("gc-timer-spy: GC event tracing enabled");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    int count = g_gc_count.load();
    HP_INFO("gc-timer-spy statistics:");
    HP_INFO("  GC cycles observed: %d", count);
}
