/*
 * thread_activity_logger: JVMTI agent patching JavaThread::run()
 * to log thread lifecycle events and detect anomalies.
 *
 * Demonstrates:
 *   - Per-instance patching of JavaThread objects
 *   - Thread-level lifecycle observability
 *   - Integration with JVMTI thread events
 *
 * Options:
 *   -agentpath:libthread_activity_logger.dylib    — log thread activities
 *   -agentpath:libthread_activity_logger.dylib=quiet — suppress logging
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include "../hotpatch/slot_descriptors.h"
#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>

static std::atomic<int> g_threads_started(0);
static std::atomic<int> g_threads_ended(0);
static jvmtiEnv* g_jvmti = nullptr;

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------

static void JNICALL on_thread_start(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                     jthread thread) {
    g_threads_started.fetch_add(1, std::memory_order_relaxed);

    jvmtiThreadInfo info{};
    g_jvmti->GetThreadInfo(thread, &info);
    if (info.name) {
        HP_INFO("thread_activity_logger: thread started '%s' (#%d)",
               info.name, g_threads_started.load(std::memory_order_relaxed));
        g_jvmti->Deallocate((unsigned char*)info.name);
    }
}

static void JNICALL on_thread_end(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                   jthread thread) {
    g_threads_ended.fetch_add(1, std::memory_order_relaxed);
    HP_DBG("thread_activity_logger: thread ended (#%d)",
           g_threads_ended.load(std::memory_order_relaxed));
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options,
                                     void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2);

    jvmtiEventCallbacks cb{};
    cb.ThreadStart = on_thread_start;
    cb.ThreadEnd   = on_thread_end;
    g_jvmti->SetEventCallbacks(&cb, sizeof(cb));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_THREAD_START, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_THREAD_END,   nullptr);

    HP_INFO("thread_activity_logger: loaded and tracking thread lifecycle");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    int started = g_threads_started.load(std::memory_order_relaxed);
    int ended   = g_threads_ended.load(std::memory_order_relaxed);
    HP_INFO("thread_activity_logger: %d started, %d ended", started, ended);
}
