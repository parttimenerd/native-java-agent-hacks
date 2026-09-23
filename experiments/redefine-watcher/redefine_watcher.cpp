#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <string>

static jvmtiEnv* g_jvmti = nullptr;
static std::atomic<long long> g_loaded{0};
static std::atomic<long long> g_prepared{0};

static jstring JNICALL native_watcher_summary(JNIEnv* env, jclass) {
    std::string summary =
        "loaded=" + std::to_string(g_loaded.load(std::memory_order_relaxed)) +
        " prepared=" + std::to_string(g_prepared.load(std::memory_order_relaxed)) +
        " policy=no-redefine";
    return env->NewStringUTF(summary.c_str());
}

static void register_natives(JNIEnv* env) {
    jclass demo = env->FindClass("Demo");
    JNINativeMethod methods[] = {
        {(char*)"watcherSummary", (char*)"()Ljava/lang/String;", (void*)native_watcher_summary},
    };
    env->RegisterNatives(demo, methods, 1);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    register_natives(env);
}

static void JNICALL on_class_load(jvmtiEnv*, JNIEnv*, jthread, jclass) {
    g_loaded.fetch_add(1, std::memory_order_relaxed);
}

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv*, jthread, jclass) {
    g_prepared.fetch_add(1, std::memory_order_relaxed);
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_loaded.store(0, std::memory_order_relaxed);
    g_prepared.store(0, std::memory_order_relaxed);
}

extern "C" JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char*, void*) {
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiEventCallbacks cbs = {};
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
