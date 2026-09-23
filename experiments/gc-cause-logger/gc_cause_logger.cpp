#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <string>

static JavaVM* g_vm = nullptr;
static jvmtiEnv* g_jvmti = nullptr;
static std::atomic<unsigned long long> g_native_calls{0};

static std::string jstring_to_utf8(JNIEnv* env, jstring value) {
    if (value == nullptr) return {};
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) return {};
    std::string result(chars);
    env->ReleaseStringUTFChars(value, chars);
    return result;
}

static jstring JNICALL native_gc_summary(JNIEnv* env, jclass) {
    g_native_calls.fetch_add(1, std::memory_order_relaxed);

    jclass management_factory = env->FindClass("java/lang/management/ManagementFactory");
    jmethodID get_beans = env->GetStaticMethodID(management_factory, "getGarbageCollectorMXBeans",
                                                 "()Ljava/util/List;");
    jobject beans = env->CallStaticObjectMethod(management_factory, get_beans);

    jclass list_class = env->FindClass("java/util/List");
    jmethodID size_mid = env->GetMethodID(list_class, "size", "()I");
    jmethodID get_mid = env->GetMethodID(list_class, "get", "(I)Ljava/lang/Object;");

    jclass gc_bean_class = env->FindClass("java/lang/management/GarbageCollectorMXBean");
    jmethodID get_name_mid = env->GetMethodID(gc_bean_class, "getName", "()Ljava/lang/String;");
    jmethodID get_count_mid = env->GetMethodID(gc_bean_class, "getCollectionCount", "()J");

    jint size = env->CallIntMethod(beans, size_mid);
    long long total_count = 0;
    std::string summary = "collectors=" + std::to_string(size) + " [";
    for (jint i = 0; i < size; i++) {
        jobject bean = env->CallObjectMethod(beans, get_mid, i);
        jstring name = (jstring)env->CallObjectMethod(bean, get_name_mid);
        jlong count = env->CallLongMethod(bean, get_count_mid);
        if (count > 0) total_count += count;
        if (i != 0) summary += ", ";
        summary += jstring_to_utf8(env, name) + ":" + std::to_string((long long)count);
        env->DeleteLocalRef(name);
        env->DeleteLocalRef(bean);
    }
    summary += "] totalCount=" + std::to_string(total_count);
    return env->NewStringUTF(summary.c_str());
}

static void register_natives(JNIEnv* env) {
    jclass demo = env->FindClass("Demo");
    JNINativeMethod methods[] = {
        {(char*)"gcSummary", (char*)"()Ljava/lang/String;", (void*)native_gc_summary},
    };
    env->RegisterNatives(demo, methods, 1);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    register_natives(env);
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_native_calls.store(0, std::memory_order_relaxed);
}

extern "C" JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char*, void*) {
    g_vm = vm;
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiEventCallbacks cbs = {};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
