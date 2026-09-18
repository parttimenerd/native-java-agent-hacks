/*
 * injector — JVMTI ThrowException injector for exception-suppressor test.
 *
 * Waits until a thread named "victim" exists, then calls jvmti->ThrowException()
 * on it to inject a RuntimeException asynchronously.  JVMTI ThrowException
 * creates an AsyncExceptionHandshake and delivers it through exactly the vtable
 * slot that exception-suppressor patches — so if the suppressor is also loaded,
 * the victim thread never sees the exception.
 *
 * Usage (always load suppressor first, then this agent):
 *   java -agentpath:libexception_suppressor.dylib
 *        -agentpath:libinjector.dylib
 *        -cp . Demo
 */

#include <jvmti.h>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>

static jvmtiEnv* g_jvmti = nullptr;
static JavaVM*   g_jvm   = nullptr;

// Find the thread named "victim" and inject a RuntimeException into it.
static void inject(JNIEnv* env) {
    jint       count   = 0;
    jthread*   threads = nullptr;
    g_jvmti->GetAllThreads(&count, &threads);

    jthread target = nullptr;
    for (int i = 0; i < count; i++) {
        jvmtiThreadInfo info{};
        g_jvmti->GetThreadInfo(threads[i], &info);
        if (info.name && strcmp(info.name, "victim") == 0) {
            target = threads[i];
            g_jvmti->Deallocate((unsigned char*)info.name);
            break;
        }
        g_jvmti->Deallocate((unsigned char*)info.name);
    }
    g_jvmti->Deallocate((unsigned char*)threads);

    if (!target) {
        fprintf(stderr, "[injector] victim thread not found yet\n");
        return;
    }

    jclass exc_class = env->FindClass("java/lang/RuntimeException");
    if (!exc_class) { fprintf(stderr, "[injector] RuntimeException not found\n"); return; }

    jmethodID ctor = env->GetMethodID(exc_class, "<init>", "(Ljava/lang/String;)V");
    jstring   msg  = env->NewStringUTF("injected by JVMTI ThrowException");
    jobject   exc  = env->NewObject(exc_class, ctor, msg);

    // StopThread creates an AsyncExceptionHandshake — exactly the path the suppressor patches.
    jvmtiError err = g_jvmti->StopThread(target, (jthrowable)exc);
    if (err == JVMTI_ERROR_NONE)
        fprintf(stderr, "[injector] StopThread fired on victim → RuntimeException injected via AsyncExceptionHandshake\n");
    else
        fprintf(stderr, "[injector] StopThread failed: error %d\n", (int)err);
}

// Background thread: wait 600 ms for victim to start, then inject.
static void* injector_thread(void*) {
    usleep(600 * 1000);

    JNIEnv* env = nullptr;
    g_jvm->AttachCurrentThreadAsDaemon((void**)&env, nullptr);
    inject(env);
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
    vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2);

    jvmtiCapabilities caps{};
    caps.can_signal_thread = 1;
    g_jvmti->AddCapabilities(&caps);

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    return 0;
}
