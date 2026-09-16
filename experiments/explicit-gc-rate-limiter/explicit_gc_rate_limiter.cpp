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
#include "slots.h"

using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext      g_ctx;
static execute_fn_t          g_orig = nullptr;
static std::atomic<uint64_t> g_allowed{0};
static std::atomic<uint64_t> g_blocked{0};
static std::atomic<uint64_t> g_next_allowed_ms{0};
static std::atomic<uint64_t> g_cooldown_ms{4000};

static uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
    }
}

static void replacement_execute(void* self, int source, void* thread) {
    const uint64_t cooldown = g_cooldown_ms.load(std::memory_order_relaxed);
    const uint64_t now = now_ms();

    while (true) {
        uint64_t allowed_at = g_next_allowed_ms.load(std::memory_order_relaxed);
        if (now < allowed_at) {
            uint64_t seq = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
            fprintf(stderr,
                    "[explicit-gc-rate-limiter] blocked explicit GC seq=%llu source=%s(%d) cooldown_remaining_ms=%llu\n",
                    (unsigned long long)seq,
                    source_name(source), source,
                    (unsigned long long)(allowed_at - now));
            return;
        }
        if (g_next_allowed_ms.compare_exchange_weak(allowed_at, now + cooldown,
                                                    std::memory_order_relaxed,
                                                    std::memory_order_relaxed)) {
            uint64_t seq = g_allowed.fetch_add(1, std::memory_order_relaxed) + 1;
            fprintf(stderr,
                    "[explicit-gc-rate-limiter] allowing explicit GC seq=%llu source=%s(%d) next_window_ms=%llu\n",
                    (unsigned long long)seq,
                    source_name(source), source,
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
    { const_cast<char*>("allowedRequests"), const_cast<char*>("()J"), (void*)n_allowed_requests },
    { const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests },
    { const_cast<char*>("cooldownMillis"), const_cast<char*>("()J"), (void*)n_cooldown_millis },
};

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    if (options) {
        const char* p = strstr(options, "cooldown_ms=");
        if (p) {
            p += strlen("cooldown_ms=");
            unsigned long long v = strtoull(p, nullptr, 10);
            if (v > 0) g_cooldown_ms.store((uint64_t)v, std::memory_order_relaxed);
        }
    }

    jint rc = g_ctx.init(vm, options, "explicit-gc-rate-limiter")
        .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE, replacement_execute)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("explicit-gc-rate-limiter: patch reverted on VMDeath (allowed=%llu blocked=%llu)",
                    (unsigned long long)g_allowed.load(),
                    (unsigned long long)g_blocked.load());
        })
        .commit();
    if (rc == JNI_OK) g_orig = (execute_fn_t)g_ctx.patches_[0].orig_fn;
    return rc;
}
