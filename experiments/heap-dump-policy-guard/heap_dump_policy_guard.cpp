/*
 * heap-dump-policy-guard — refuse `jcmd <pid> GC.heap_dump ...`
 *
 * Patches HeapDumpDCmd::execute(DCmdSource, JavaThread*) (vtable slot 2,
 * verified by descriptor) — the operator-facing heap dump command used by
 * jcmd / attach API.  The replacement logs the request and drops it, so no
 * HPROF file is written.
 *
 * Hot-path discipline: no malloc, no JVM locks, fprintf to stderr only.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🛡️ Good-karma policy guard
 */

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

#include "hotpatch/hotpatch.h"
#include "slots.h"

using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext      g_ctx;
static execute_fn_t          g_orig = nullptr;
static std::atomic<uint64_t> g_blocked{0};

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
    }
}

static void replacement_execute(void* /*self*/, int source, void* /*thread*/) {
    uint64_t seq = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
    fprintf(stderr,
            "[heap-dump-policy-guard] blocked GC.heap_dump seq=%llu source=%s(%d)"
            " — request refused by policy; no HPROF written\n",
            (unsigned long long)seq, source_name(source), source);
}

static jlong JNICALL n_blocked_requests(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_blocked.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests },
};

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    jint rc = g_ctx.init(vm, options, "heap-dump-policy-guard")
        .patch<execute_fn_t>(hp::slots::HEAPDUMP_DCMD_EXECUTE, replacement_execute)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("heap-dump-policy-guard: patch reverted on VMDeath (%llu heap dumps refused)",
                    (unsigned long long)g_blocked.load());
        })
        .commit();
    if (rc == JNI_OK) g_orig = (execute_fn_t)g_ctx.patches_[0].orig_fn;
    (void)g_orig;
    return rc;
}
