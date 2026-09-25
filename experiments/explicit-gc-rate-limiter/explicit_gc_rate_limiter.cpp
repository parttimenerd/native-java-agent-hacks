/*
 * explicit-gc-rate-limiter — allow one `jcmd <pid> GC.run`, suppress repeats
 * within a cooldown window.
 */

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>
#include <time.h>
#include <stdlib.h>

#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext g_ctx("explicit-gc-rate-limiter");
static execute_fn_t g_orig = nullptr;
static jvmtiEnv* g_jvmti = nullptr;
static std::atomic<uint64_t> g_allowed{0};
static std::atomic<uint64_t> g_blocked{0};
static std::atomic<uint64_t> g_next_allowed_ms{0};
static std::atomic<uint64_t> g_cooldown_ms{4000};
static std::atomic<bool> g_cleanup_done{false};

static const char* source_name(int source) {
    switch (source) {
    case 1:
        return "Internal";
    case 2:
        return "AttachAPI";
    case 4:
        return "MBean";
    default:
        return "Unknown";
    }
}

static uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void configure_cooldown_ms(const char* options) {
    if (!options) return;

    const char* cooldown = strstr(options, "cooldown_ms=");
    if (!cooldown) return;

    cooldown += strlen("cooldown_ms=");
    unsigned long long value = strtoull(cooldown, nullptr, 10);
    if (value > 0) {
        g_cooldown_ms.store((uint64_t)value, std::memory_order_relaxed);
    }
}

static void cleanup_agent(const char* reason) {
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;

    g_ctx.revert_all();
    HP_INFO("explicit-gc-rate-limiter: patch reverted on %s (allowed=%llu blocked=%llu)", reason,
            (unsigned long long)g_allowed.load(std::memory_order_relaxed),
            (unsigned long long)g_blocked.load(std::memory_order_relaxed));
}

static void replacement_execute(void* self, int source, void* thread) {
    const uint64_t cooldown = g_cooldown_ms.load(std::memory_order_relaxed);
    const uint64_t now = now_ms();

    while (true) {
        uint64_t allowed_at = g_next_allowed_ms.load(std::memory_order_relaxed);
        if (now < allowed_at) {
            uint64_t seq = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
            fprintf(stderr,
                    "[explicit-gc-rate-limiter] blocked explicit GC seq=%llu source=%s(%d) "
                    "cooldown_remaining_ms=%llu\n",
                    (unsigned long long)seq, source_name(source), source,
                    (unsigned long long)(allowed_at - now));
            return;
        }
        if (g_next_allowed_ms.compare_exchange_weak(
                allowed_at, now + cooldown, std::memory_order_relaxed, std::memory_order_relaxed)) {
            uint64_t seq = g_allowed.fetch_add(1, std::memory_order_relaxed) + 1;
            fprintf(stderr,
                    "[explicit-gc-rate-limiter] allowing explicit GC seq=%llu source=%s(%d) "
                    "next_window_ms=%llu\n",
                    (unsigned long long)seq, source_name(source), source,
                    (unsigned long long)(now + cooldown));
            g_orig(self, source, thread);
            return;
        }
    }
}

static jlong JNICALL n_allowed_requests(JNIEnv*, jclass) {
    return (jlong)g_allowed.load(std::memory_order_relaxed);
}
static jlong JNICALL n_blocked_requests(JNIEnv*, jclass) {
    return (jlong)g_blocked.load(std::memory_order_relaxed);
}
static jlong JNICALL n_cooldown_millis(JNIEnv*, jclass) {
    return (jlong)g_cooldown_ms.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("allowedRequests"), const_cast<char*>("()J"), (void*)n_allowed_requests},
    {const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests},
    {const_cast<char*>("cooldownMillis"), const_cast<char*>("()J"), (void*)n_cooldown_millis},
};

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup_agent("VMDeath");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    g_allowed.store(0, std::memory_order_relaxed);
    g_blocked.store(0, std::memory_order_relaxed);
    g_next_allowed_ms.store(0, std::memory_order_relaxed);
    g_cleanup_done.store(false, std::memory_order_relaxed);
    configure_cooldown_ms(options);

    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& p = g_ctx.patch_vtable<execute_fn_t>(SYSTEMGC_DCMD_EXECUTE, replacement_execute);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup_agent("Agent_OnUnload");
}
