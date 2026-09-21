/*
 * hotpatch_jni.h — JNI native method registration helper.
 *
 * Separate from hotpatch.h so that agents without JNI natives don't pull in
 * this code. Include after hotpatch.h and jni.h/jvmti.h.
 *
 * Usage:
 *   static hp::NativeRegistrar g_natives("LDemo;", kNatives,
 *                                        sizeof(kNatives)/sizeof(kNatives[0]));
 *   // In your JVMTI ClassPrepare callback:
 *   g_natives.on_class_prepare(jvmti, jni, klass);
 */
#pragma once
#include <jvmti.h>
#include <jni.h>
#include <cstring>

namespace hp {

/// Registers JNI native methods for one class when it is prepared.
/// Declare at file scope. Call on_class_prepare() from your JVMTI ClassPrepare callback.
struct NativeRegistrar {
    const char*            class_sig;
    const JNINativeMethod* methods;
    int                    count;

    NativeRegistrar(const char* sig, const JNINativeMethod* m, int n)
        : class_sig(sig), methods(m), count(n) {}

    /// Call from JVMTI ClassPrepare callback.
    void on_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jclass klass) const {
        char* sig = nullptr;
        if (jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
        if (strcmp(sig, class_sig) == 0)
            jni->RegisterNatives(klass, methods, count);
        jvmti->Deallocate((unsigned char*)sig);
    }
};

/// Enable JVMTI ClassPrepare events and store registrar pointer in env-local storage.
/// `ctx_ptr` is any pointer you want to retrieve in the callback.
inline void enable_class_prepare(jvmtiEnv* jvmti, void* ctx_ptr = nullptr) {
    if (ctx_ptr) jvmti->SetEnvironmentLocalStorage(ctx_ptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
}

} // namespace hp
