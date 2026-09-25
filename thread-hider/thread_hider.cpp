/*
 * thread_hider: JVMTI agent that hides a specific Java thread from all external
 * thread visibility mechanisms.
 *
 * Technique: per-instance vtable swap on the target JavaThread object.
 * The JavaThread vtable is shared by all Java threads. We make a heap copy,
 * patch the relevant virtual methods to return the "hidden" values, and swap
 * the vptr in the target thread's object to point to our copy.
 *
 * Patched vtable slots (confirmed for SapMachine 25 aarch64, __ZTV10JavaThread):
 *   vptr[10] is_hidden_from_external_view() → true
 *     Hides thread from: JVMTI GetAllThreads, GetAllStackTraces,
 *     Thread.getAllStackTraces(), JConsole, VisualVM, JFR thread lists,
 *     jstack -l output, JVM thread dumps (kill -3 / jcmd Thread.print)
 *
 * Slot mapping verified by disassembling ThreadsListEnumeratorC2 which calls
 * vptr[0x50/8] = vptr[10] to filter hidden threads.
 *
 * The thread to hide is specified via agent options:
 *   -agentpath:libthread_hider.dylib=<thread-name>
 * Default: "main"
 *
 * Java API (registered via JVMTI ClassPrepare on ThreadHider):
 *   static native void hideCurrentThread()
 *   static native void showCurrentThread()
 *   static native boolean isHidden()
 *
 * Verified on: SapMachine 25 aarch64 macOS.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <string>
#include <mutex>
#include <unordered_map>

// ---------------------------------------------------------------------------
// Per-thread vtable patches
// ---------------------------------------------------------------------------
static std::mutex g_hidden_lock;
static std::unordered_map<uintptr_t, hp::InstanceVtablePatch*> g_hidden_threads;

static bool replacement_is_hidden(void* /*self*/) {
    return true;
}

// is_hidden_from_external_view is defined on Thread (base class), not
// overridden by JavaThread — scan the JavaThread vtable, match the Thread
// implementation via demangled name.
// Thread::is_hidden_from_external_view() const — single zero-arg overload, virtual;
// const anchor pins it against the libjvm symbols.
static const hp::SlotSpec k_is_hidden_slot =
    HP_SLOT_INHERITED_ARGS(JavaThread, Thread, is_hidden_from_external_view, const);

// ---------------------------------------------------------------------------
// JVMTI helper: resolve jthread → native JavaThread*
// ---------------------------------------------------------------------------
static jvmtiEnv* g_jvmti = nullptr;

static void* get_native_thread(JNIEnv* jni, jthread thread) {
    jclass threadClass = jni->FindClass("java/lang/Thread");
    if (!threadClass) return nullptr;
    jfieldID eetopField = jni->GetFieldID(threadClass, "eetop", "J");
    if (!eetopField) {
        jni->ExceptionClear();
        HP_ERR("eetop field not found in Thread");
        return nullptr;
    }
    jlong eetop = jni->GetLongField(thread, eetopField);
    return (void*)eetop;
}

// ---------------------------------------------------------------------------
// Core hide/show operations
// ---------------------------------------------------------------------------
static bool hide_thread(void* native_thread) {
    if (!native_thread) return false;
    std::lock_guard<std::mutex> lock(g_hidden_lock);

    uintptr_t key = (uintptr_t)native_thread;
    if (g_hidden_threads.count(key)) return true;

    auto* patch = new hp::InstanceVtablePatch();
    if (!patch->apply(native_thread, k_is_hidden_slot, (void*)replacement_is_hidden)) {
        delete patch;
        return false;
    }
    g_hidden_threads[key] = patch;
    HP_INFO("thread %p hidden (vptr swapped)", native_thread);
    return true;
}

static bool show_thread(void* native_thread) {
    if (!native_thread) return false;
    std::lock_guard<std::mutex> lock(g_hidden_lock);

    uintptr_t key = (uintptr_t)native_thread;
    auto it = g_hidden_threads.find(key);
    if (it == g_hidden_threads.end()) return false;

    it->second->revert();
    delete it->second;
    g_hidden_threads.erase(it);
    HP_INFO("thread %p shown (vptr restored)", native_thread);
    return true;
}

// ---------------------------------------------------------------------------
// Java native API
// ---------------------------------------------------------------------------
static void JNICALL java_hide_current_thread(JNIEnv* jni, jclass /*cls*/) {
    jthread current = nullptr;
    if (g_jvmti->GetCurrentThread(&current) != JVMTI_ERROR_NONE) return;
    void* native = get_native_thread(jni, current);
    if (!native) {
        HP_ERR("could not get native thread for current thread");
        return;
    }
    hide_thread(native);
    jni->DeleteLocalRef(current);
}

static void JNICALL java_show_current_thread(JNIEnv* jni, jclass /*cls*/) {
    jthread current = nullptr;
    if (g_jvmti->GetCurrentThread(&current) != JVMTI_ERROR_NONE) return;
    void* native = get_native_thread(jni, current);
    if (!native) return;
    show_thread(native);
    jni->DeleteLocalRef(current);
}

static jboolean JNICALL java_is_hidden(JNIEnv* jni, jclass /*cls*/) {
    jthread current = nullptr;
    if (g_jvmti->GetCurrentThread(&current) != JVMTI_ERROR_NONE) return JNI_FALSE;
    void* native = get_native_thread(jni, current);
    jni->DeleteLocalRef(current);
    if (!native) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(g_hidden_lock);
    return g_hidden_threads.count((uintptr_t)native) ? JNI_TRUE : JNI_FALSE;
}

static const JNINativeMethod kNativeMethods[] = {
    {const_cast<char*>("hideCurrentThread"), const_cast<char*>("()V"),
     (void*)java_hide_current_thread},
    {const_cast<char*>("showCurrentThread"), const_cast<char*>("()V"),
     (void*)java_show_current_thread},
    {const_cast<char*>("isHidden"), const_cast<char*>("()Z"), (void*)java_is_hidden},
};

// ---------------------------------------------------------------------------
// JVMTI ClassPrepare — register natives when ThreadHider is loaded
// ---------------------------------------------------------------------------
static void JNICALL on_class_prepare(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread /*thread*/,
                                     jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = strcmp(sig, "LThreadHider;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;

    HP_INFO("ThreadHider class loaded — registering native methods");
    jni->RegisterNatives(klass, kNativeMethods, sizeof(kNativeMethods) / sizeof(kNativeMethods[0]));
}

// ---------------------------------------------------------------------------
// JVMTI entry points
// ---------------------------------------------------------------------------
static char* g_target_thread_name = nullptr;

static void JNICALL on_thread_start(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread thread) {
    if (!g_target_thread_name) return;

    jvmtiThreadInfo info{};
    if (g_jvmti->GetThreadInfo(thread, &info) != JVMTI_ERROR_NONE) return;
    bool match = info.name && strcmp(info.name, g_target_thread_name) == 0;
    if (info.name) g_jvmti->Deallocate((unsigned char*)info.name);

    if (match) {
        void* native = get_native_thread(jni, thread);
        if (native) {
            HP_INFO("auto-hiding thread '%s' @ %p", g_target_thread_name, native);
            hide_thread(native);
        }
    }
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    std::lock_guard<std::mutex> lock(g_hidden_lock);
    for (auto& [key, patch] : g_hidden_threads) {
        patch->revert();
        delete patch;
    }
    g_hidden_threads.clear();
    HP_INFO("VMDeath — all vtables restored");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("GetEnv failed");
        return JNI_ERR;
    }

    if (options && options[0] && !strstr(options, "quiet") && !strstr(options, "verbose")) {
        g_target_thread_name = strdup(options);
        HP_INFO("will auto-hide thread named '%s'", options);
    }

    jvmtiCapabilities caps{};
    caps.can_generate_all_class_hook_events = 1;
    if (!hp::add_capabilities(g_jvmti, "thread-hider", &caps)) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = on_vm_death;
    cbs.ClassPrepare = on_class_prepare;
    cbs.ThreadStart = on_thread_start;
    if (!hp::setup_events(g_jvmti, "thread-hider", cbs,
                          {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;
    if (g_target_thread_name &&
        !hp::enable_events(g_jvmti, "thread-hider", {JVMTI_EVENT_THREAD_START}))
        return JNI_ERR;

    HP_INFO("agent loaded");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
