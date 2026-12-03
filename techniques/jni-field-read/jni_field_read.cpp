/*
 * jni_field_read.cpp — JVMTI agent demo of JNI field read/write.
 *
 * Technique: given a Java Thread object, use JNI GetFieldID / GetLongField to
 * read the private long field `eetop` which holds the native JavaThread* pointer.
 * This is the bridge from a Java object reference to the native representation
 * of the same thread.
 *
 *   Java world                    native world
 *   ┌─────────────────────┐       ┌────────────────────────────────┐
 *   │  java.lang.Thread   │       │  JavaThread* (C++ HotSpot obj) │
 *   │    long eetop ───────┼──────►│  _thread_state, _osthread, … │
 *   └─────────────────────┘       └────────────────────────────────┘
 *
 * The same GetFieldID/GetLongField pattern is used throughout the agents in
 * this repository to retrieve JavaThread* pointers whenever a JNI jobject
 * reference to a Thread is available (e.g. in JVMTI event callbacks that
 * supply jthread).
 *
 * No JVMTI debugger APIs are used.  Verification is done purely through JNI
 * and JVMTI GetCurrentThread.
 *
 * Usage:
 *   java -agentpath:libjni_field_read.{dylib,so} -cp . Demo
 *
 * Expected output:
 *   [jni-field-read] eetop field id: ...
 *   [jni-field-read] eetop on main thread: 0x<native_ptr>
 *   [jni-field-read] native pointer is non-null and plausibly aligned: PASS
 *   DEMO-PASS
 */

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"

#include <cstdio>
#include <cstdint>

static JavaVM* g_jvm = nullptr;

// ── JVMTI callbacks ──────────────────────────────────────────────────────────

static void JNICALL on_vm_start(jvmtiEnv* jvmti, JNIEnv* env) {
    (void)jvmti;
    printf("[jni-field-read] Goal: read Thread.eetop via JNI to get the native JavaThread* "
           "pointer.\n\n");

    // Locate the eetop field on java.lang.Thread.
    // eetop is a package-private long field holding the native thread pointer.
    jclass thread_class = env->FindClass("java/lang/Thread");
    if (!thread_class) {
        HP_ERR("jni-field-read: could not find java.lang.Thread");
        return;
    }

    jfieldID eetop_id = env->GetFieldID(thread_class, "eetop", "J");
    if (!eetop_id) {
        HP_ERR("jni-field-read: could not find Thread.eetop field");
        return;
    }
    printf("[jni-field-read] eetop field located on java.lang.Thread (via GetFieldID)\n");

    // Get the current thread as a jobject and read eetop from it.
    jthread cur = nullptr;
    jvmtiError err = jvmti->GetCurrentThread(&cur);
    if (err != JVMTI_ERROR_NONE || !cur) {
        HP_ERR("jni-field-read: GetCurrentThread failed (%d)", (int)err);
        return;
    }

    jlong eetop = env->GetLongField(cur, eetop_id);
    printf("[jni-field-read] JavaThread* (native) on main thread: %p\n",
           (void*)(uintptr_t)(unsigned long long)eetop);

    // A valid JavaThread* must be non-null and at least 8-byte aligned.
    bool ok = (eetop != 0) && ((eetop & 0x7) == 0);
    printf("[jni-field-read] pointer is non-null and 8-byte aligned: %s\n", ok ? "PASS" : "FAIL");

    if (!ok) {
        fprintf(stderr, "[jni-field-read] FAIL: eetop value is not a plausible pointer\n");
    }

    env->DeleteLocalRef(cur);
    env->DeleteLocalRef(thread_class);
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*env*/) {}

// ── Agent entry point ────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* jvm, char* /*options*/, void* /*reserved*/) {
    g_jvm = jvm;
    jvmtiEnv* jvmti = nullptr;
    if (jvm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_11) != JNI_OK) {
        fprintf(stderr, "jni-field-read: GetEnv(JVMTI) failed\n");
        return JNI_ERR;
    }

    jvmtiCapabilities caps{};
    if (!hp::add_capabilities(jvmti, "jni-field-read", &caps)) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMStart = on_vm_start;
    cbs.VMDeath = on_vm_death;
    if (!hp::setup_events(jvmti, "jni-field-read", cbs,
                          {JVMTI_EVENT_VM_START, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*jvm*/) {}
