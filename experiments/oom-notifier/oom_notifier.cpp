#include <jni.h>
#include <jvmti.h>

#include <atomic>

static jvmtiEnv* g_jvmti = nullptr;
static jclass g_oom_class = nullptr;
static std::atomic<long long> g_oom_count{0};

static jlong JNICALL native_oom_count(JNIEnv*, jclass) {
    return (jlong)g_oom_count.load(std::memory_order_relaxed);
}

static void register_natives(JNIEnv* env) {
    jclass demo = env->FindClass("Demo");
    JNINativeMethod methods[] = {
        {(char*)"oomCount", (char*)"()J", (void*)native_oom_count},
    };
    env->RegisterNatives(demo, methods, 1);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    register_natives(env);
    jclass local = env->FindClass("java/lang/OutOfMemoryError");
    g_oom_class = (jclass)env->NewGlobalRef(local);
    env->DeleteLocalRef(local);
}

static void JNICALL on_exception(jvmtiEnv*, JNIEnv* env, jthread, jmethodID, jlocation,
                                 jobject exception, jmethodID, jlocation) {
    if (g_oom_class != nullptr && env->IsInstanceOf(exception, g_oom_class)) {
        long long n = g_oom_count.fetch_add(1, std::memory_order_relaxed) + 1;
        fprintf(stderr, "oom-notifier: observed OutOfMemoryError #%lld\n", n);
    }
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv* env) {
    if (g_oom_class != nullptr) {
        env->DeleteGlobalRef(g_oom_class);
        g_oom_class = nullptr;
    }
}

extern "C" JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char*, void*) {
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiCapabilities caps = {};
    caps.can_generate_exception_events = 1;
    g_jvmti->AddCapabilities(&caps);

    jvmtiEventCallbacks cbs = {};
    cbs.VMInit = on_vm_init;
    cbs.Exception = on_exception;
    cbs.VMDeath = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_EXCEPTION, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
// Needs a live JNIEnv (the handler releases a global ref).
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_8) == JNI_OK) on_vm_death(nullptr, env);
}
