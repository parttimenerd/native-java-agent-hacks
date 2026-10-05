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
#include <atomic>
#include <unordered_map>

// ---------------------------------------------------------------------------
// Per-thread vtable patches
// ---------------------------------------------------------------------------
static std::mutex g_hidden_lock;

// Per-thread patch plus a global ref to the Java thread. The ref lets VMDeath
// distinguish live threads (safe to revert) from dead-but-unmissed ones (the
// JVM may already have freed the JavaThread object — writing the original
// vptr back would be a use-after-free; GuardMalloc turns this into SIGSEGV).
struct HiddenThread {
    hp::InstanceVtablePatch* patch;
    jobject jref;
};
static std::unordered_map<uintptr_t, HiddenThread> g_hidden_threads;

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
static JavaVM* g_vm = nullptr;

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
static bool hide_thread(JNIEnv* jni, void* native_thread, jthread thread) {
    if (!native_thread) return false;
    std::lock_guard<std::mutex> lock(g_hidden_lock);

    uintptr_t key = (uintptr_t)native_thread;
    if (g_hidden_threads.count(key)) return true;

    auto* patch = new hp::InstanceVtablePatch();
    if (!patch->apply(native_thread, k_is_hidden_slot, (void*)replacement_is_hidden)) {
        delete patch;
        return false;
    }
    // Keep a global ref so VMDeath can ask JVMTI whether the thread is still
    // alive before touching its native object (see on_vm_death).
    jobject jref = jni ? jni->NewGlobalRef(thread) : nullptr;
    if (jni && !jref) {
        patch->revert();
        delete patch;
        return false;
    }
    g_hidden_threads[key] = {patch, jref};
    HP_INFO("thread %p hidden (vptr swapped)", native_thread);
    return true;
}

static bool show_thread(JNIEnv* jni, void* native_thread) {
    if (!native_thread) return false;
    std::lock_guard<std::mutex> lock(g_hidden_lock);

    uintptr_t key = (uintptr_t)native_thread;
    auto it = g_hidden_threads.find(key);
    if (it == g_hidden_threads.end()) return false;

    it->second.patch->revert();
    delete it->second.patch;
    if (jni && it->second.jref) jni->DeleteGlobalRef(it->second.jref);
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
    hide_thread(jni, native, current);
    jni->DeleteLocalRef(current);
}

static void JNICALL java_show_current_thread(JNIEnv* jni, jclass /*cls*/) {
    jthread current = nullptr;
    if (g_jvmti->GetCurrentThread(&current) != JVMTI_ERROR_NONE) return;
    void* native = get_native_thread(jni, current);
    if (!native) return;
    show_thread(jni, native);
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
            hide_thread(jni, native, thread);
        }
    }
}

// A hidden thread that exits without being shown again leaves its entry in
// g_hidden_threads pointing at a JavaThread object the JVM frees on exit.
// Without this unhide hook, the VMDeath revert would write the original vptr
// into freed memory (GuardMalloc turns this into a deterministic SIGSEGV in
// hp::InstanceVtablePatch::revert), and a later thread allocated at the same
// address would be reported hidden without ever being patched. eetop is still
// populated when ThreadEnd fires (the JavaThread is detached after the event).
static void JNICALL on_thread_end(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread thread) {
    void* native = get_native_thread(jni, thread);
    if (native) show_thread(jni, native);
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;

    // GetThreadInfo cannot be used as a liveness probe here: on SapMachine 25
    // it returns JVMTI_ERROR_NONE for terminated threads when the Thread oop
    // is still valid (jvmtiEnv.cpp "We have a valid thread_oop so we can
    // return some thread info"). Thread.eetop is likewise unreliable: it is
    // not zeroed promptly, so a terminated thread's eetop can still carry the
    // address of the (already freed) JavaThread. GetThreadState is reliable:
    // a terminated thread yields JVMTI_ERROR_THREAD_NOT_ALIVE or state
    // JVMTI_THREAD_STATE_TERMINATED via the oop fallback path.
    JNIEnv* vmd_jni = nullptr;
    JavaVM* vm = g_vm;
    if (vm && vm->GetEnv((void**)&vmd_jni, JNI_VERSION_1_2) != JNI_OK) vmd_jni = nullptr;

    size_t reverted = 0, skipped_dead = 0;
    {
        std::lock_guard<std::mutex> lock(g_hidden_lock);
        for (auto& [key, e] : g_hidden_threads) {
            // ThreadEnd is not guaranteed to fire for threads that exit while
            // the VM is already shutting down (or when scheduling is heavily
            // perturbed). If it didn't, the JVM may have freed the JavaThread
            // object already; reverting would write the original vptr into
            // freed memory (use-after-free — GuardMalloc turns it into
            // SIGSEGV). Only revert when the thread is provably still alive.
            bool alive = false;
            if (e.jref) {
                jint tstate = 0;
                jvmtiError serr = g_jvmti->GetThreadState((jthread)e.jref, &tstate);
                if (serr == JVMTI_ERROR_NONE) alive = (tstate & JVMTI_THREAD_STATE_TERMINATED) == 0;
            }
            if (alive) {
                e.patch->revert();
                ++reverted;
            } else {
                // Dead thread, object possibly freed: never write the vptr.
                // The destructor would revert() again via RAII, so disarm the
                // vptr write with abandon() first (it only frees our copy).
                e.patch->abandon();
                ++skipped_dead;
            }
            delete e.patch;
            if (e.jref && vmd_jni) vmd_jni->DeleteGlobalRef(e.jref);
        }
        g_hidden_threads.clear();
    }
    HP_INFO("VMDeath — %zu vtable(s) restored, %zu dead-thread patch copie(s) freed", reverted,
            skipped_dead);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    g_vm = vm;
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("GetEnv failed");
        return JNI_ERR;
    }

    // The whole options string is the target thread name — unless it is exactly
    // a log-level keyword. Whole-word match (not strstr) so a name that merely
    // *contains* "quiet"/"verbose"/"trace" is still honoured, not dropped.
    if (options && options[0] && !hp::is_log_keyword(options)) {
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
    cbs.ThreadEnd = on_thread_end;
    if (!hp::setup_events(
            g_jvmti, "thread-hider", cbs,
            {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_THREAD_END}))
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
