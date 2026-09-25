/*
 * injector — fires multiple different exception types via JVMTI StopThread
 * to verify exception-suppressor intercepts all of them.
 *
 * Injects one exception every 400 ms into the thread named "victim":
 *   1. RuntimeException
 *   2. IllegalStateException
 *   3. NullPointerException   (normally unchecked, here thrown async)
 *   4. OutOfMemoryError       (the canonical async exception)
 *   5. StackOverflowError
 *
 * All go through AsyncExceptionHandshake::do_thread — the single vtable
 * slot patched by exception-suppressor.
 */

#include <jvmti.h>
#include <jni.h>
#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include <pthread.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>

static jvmtiEnv* g_jvmti = nullptr;
static JavaVM* g_jvm = nullptr;

static jthread find_victim(JNIEnv*) {
    jint count = 0;
    jthread* threads = nullptr;
    g_jvmti->GetAllThreads(&count, &threads);
    jthread target = nullptr;
    for (int i = 0; i < count; i++) {
        jvmtiThreadInfo info{};
        g_jvmti->GetThreadInfo(threads[i], &info);
        bool match = info.name && strcmp(info.name, "victim") == 0;
        g_jvmti->Deallocate((unsigned char*)info.name);
        if (match) {
            target = threads[i];
            break;
        }
    }
    g_jvmti->Deallocate((unsigned char*)threads);
    return target;
}

static void fire(JNIEnv* env, jthread target, const char* class_name) {
    jclass cls = env->FindClass(class_name);
    if (!cls) {
        fprintf(stderr, "[injector] class %s not found\n", class_name);
        return;
    }
    jmethodID ctor = env->GetMethodID(cls, "<init>", "(Ljava/lang/String;)V");
    jstring msg = env->NewStringUTF("injected async");
    jobject exc = env->NewObject(cls, ctor, msg);
    jvmtiError err = g_jvmti->StopThread(target, (jthrowable)exc);
    fprintf(stderr, "[injector] StopThread(%s): %s\n", class_name,
            err == JVMTI_ERROR_NONE ? "OK" : "FAILED");
    env->DeleteLocalRef(exc);
    env->DeleteLocalRef(msg);
    env->DeleteLocalRef(cls);
}

static const char* k_exceptions[] = {
    "java/lang/RuntimeException",     "java/lang/IllegalStateException",
    "java/lang/NullPointerException", "java/lang/OutOfMemoryError",
    "java/lang/StackOverflowError",
};
static constexpr int k_count = (int)(sizeof(k_exceptions) / sizeof(k_exceptions[0]));

static void* injector_thread(void*) {
    usleep(600 * 1000); // wait for victim to start

    JNIEnv* env = nullptr;
    g_jvm->AttachCurrentThreadAsDaemon((void**)&env, nullptr);

    jthread target = find_victim(env);
    if (!target) {
        fprintf(stderr, "[injector] victim thread not found\n");
        g_jvm->DetachCurrentThread();
        return nullptr;
    }

    for (int i = 0; i < k_count; i++) {
        fire(env, target, k_exceptions[i]);
        usleep(400 * 1000);
    }

    g_jvm->DetachCurrentThread();
    return nullptr;
}

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    pthread_t tid;
    pthread_create(&tid, nullptr, injector_thread, nullptr);
    pthread_detach(tid);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* /*options*/, void*) {
    g_jvm = vm;
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) {
        fprintf(stderr, "injector: GetEnv(JVMTI) failed\n");
        return JNI_ERR;
    }

    jvmtiCapabilities caps{};
    caps.can_signal_thread = 1;
    if (g_jvmti->AddCapabilities(&caps) != JVMTI_ERROR_NONE) {
        fprintf(stderr, "injector: can_signal_thread capability refused\n");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    if (!hp::setup_events(g_jvmti, "injector", cbs, {JVMTI_EVENT_VM_INIT})) return JNI_ERR;
    return 0;
}

// Nothing to revert: this agent only fires JVMTI StopThread injections.
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {}
