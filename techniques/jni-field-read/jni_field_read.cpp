/*
 * jni_field_read.cpp — JVMTI agent demo of reading and writing Java object
 * fields through JNI.
 *
 * Read: every java.lang.Thread has a field `long eetop` holding the native
 * JavaThread* pointer.  GetFieldID + GetLongField turn a jthread reference into
 * that pointer — the bridge from a Java object to HotSpot's C++ representation
 * of the same thread:
 *
 *   Java world                    native world
 *   ┌─────────────────────┐       ┌────────────────────────────────┐
 *   │  java.lang.Thread   │       │  JavaThread* (C++ HotSpot obj) │
 *   │    long eetop ──────┼──────►│  _thread_state, _osthread, …   │
 *   └─────────────────────┘       └────────────────────────────────┘
 *
 * Write: SetObjectField replaces the main thread's private `String name`
 * directly (bypassing Thread.setName), and Demo.java confirms from the Java
 * side that getName() now returns the new value.
 *
 * Both happen once, in the VMInit callback, which runs on the main thread and
 * receives it as a jthread.  VMDeath undoes the write (restores the original
 * name) so the JVM is left as it was found.  No JVMTI debugger APIs are used.
 *
 * Usage:
 *   java -agentpath:build/libjni_field_read.{dylib,so} -cp build Demo
 *
 * Expected output:
 *   [jni-field-read] JavaThread* (native) of main thread: 0x...
 *   [jni-field-read] eetop is non-null and 8-byte aligned: PASS
 *   [jni-field-read] Thread.name: 'main' -> 'jni-field-write'
 *   Demo: main thread name = jni-field-write
 *   DEMO-PASS
 *   [jni-field-read] VMDeath: restored Thread.name to 'main'
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"

#include <cstdint>
#include <cstdio>

static constexpr const char* NEW_THREAD_NAME = "jni-field-write";

// Saved by write_name() so VMDeath can restore the original name (global refs).
static jobject g_main_thread = nullptr;
static jstring g_old_name = nullptr;
static jfieldID g_name_id = nullptr;

// GetFieldID that clears the NoSuchFieldError it raises on failure.
static jfieldID field_id(JNIEnv* env, jclass cls, const char* name, const char* sig) {
    jfieldID id = env->GetFieldID(cls, name, sig);
    if (!id) {
        env->ExceptionClear();
        HP_ERR("jni-field-read: java.lang.Thread has no field %s %s", sig, name);
    }
    return id;
}

// Read Thread.eetop and sanity-check it as a JavaThread* pointer.
static void read_eetop(JNIEnv* env, jclass thread_class, jthread thread) {
    jfieldID eetop_id = field_id(env, thread_class, "eetop", "J");
    if (!eetop_id) return;

    jlong eetop = env->GetLongField(thread, eetop_id);
    printf("[jni-field-read] JavaThread* (native) of main thread: %p\n",
           reinterpret_cast<void*>(static_cast<uintptr_t>(eetop)));

    // A live JavaThread* is a non-null, at least 8-byte aligned heap pointer.
    bool ok = eetop != 0 && (eetop & 0x7) == 0;
    printf("[jni-field-read] eetop is non-null and 8-byte aligned: %s\n", ok ? "PASS" : "FAIL");
}

// Overwrite Thread.name with NEW_THREAD_NAME, remembering the old value.
static void write_name(JNIEnv* env, jclass thread_class, jthread thread) {
    jfieldID name_id = field_id(env, thread_class, "name", "Ljava/lang/String;");
    if (!name_id) return;

    auto old_name = static_cast<jstring>(env->GetObjectField(thread, name_id));
    const char* old_utf = old_name ? env->GetStringUTFChars(old_name, nullptr) : nullptr;

    jstring new_name = env->NewStringUTF(NEW_THREAD_NAME);
    if (!new_name) {
        env->ExceptionClear();
        HP_ERR("jni-field-read: NewStringUTF failed");
    } else {
        env->SetObjectField(thread, name_id, new_name);
        g_main_thread = env->NewGlobalRef(thread);
        g_old_name = old_name ? static_cast<jstring>(env->NewGlobalRef(old_name)) : nullptr;
        g_name_id = name_id;
        printf("[jni-field-read] Thread.name: '%s' -> '%s'\n", old_utf ? old_utf : "(null)",
               NEW_THREAD_NAME);
        env->DeleteLocalRef(new_name);
    }

    if (old_utf) env->ReleaseStringUTFChars(old_name, old_utf);
    if (old_name) env->DeleteLocalRef(old_name);
}

static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* env, jthread thread) {
    printf("[jni-field-read] Goal: read Thread.eetop (native JavaThread*) and write "
           "Thread.name via JNI.\n\n");

    jclass thread_class = env->FindClass("java/lang/Thread");
    if (!thread_class) {
        env->ExceptionClear();
        HP_ERR("jni-field-read: could not find java.lang.Thread");
        return;
    }
    read_eetop(env, thread_class, thread);
    write_name(env, thread_class, thread);
    env->DeleteLocalRef(thread_class);
    fflush(stdout);
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* env) {
    if (!g_main_thread) return;
    env->SetObjectField(g_main_thread, g_name_id, g_old_name);
    const char* utf = g_old_name ? env->GetStringUTFChars(g_old_name, nullptr) : nullptr;
    printf("[jni-field-read] VMDeath: restored Thread.name to '%s'\n", utf ? utf : "(null)");
    if (utf) env->ReleaseStringUTFChars(g_old_name, utf);
    env->DeleteGlobalRef(g_main_thread);
    if (g_old_name) env->DeleteGlobalRef(g_old_name);
    g_main_thread = nullptr;
    g_old_name = nullptr;
    fflush(stdout);
}

// ── Agent entry points ───────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* jvm, char* /*options*/, void* /*reserved*/) {
    jvmtiEnv* jvmti = nullptr;
    if (jvm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_11) != JNI_OK) {
        fprintf(stderr, "jni-field-read: GetEnv(JVMTI) failed\n");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    if (!hp::setup_events(jvmti, "jni-field-read", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;
    return JNI_OK;
}

// No JNIEnv is available here; the name was already restored in VMDeath.
JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*jvm*/) {}
