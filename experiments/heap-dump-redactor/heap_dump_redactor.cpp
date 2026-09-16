/*
 * heap-dump-redactor — replace operator-triggered heap dumps with a sanitized
 * placeholder HPROF file.
 *
 * Patches HeapDumpDCmd::execute(DCmdSource, JavaThread*) (vtable slot 2,
 * verified by descriptor) — the diagnostic command behind `jcmd GC.heap_dump`.
 * Instead of running the real heap dumper, the replacement writes a tiny,
 * syntactically valid HPROF header plus a short redaction note to a fixed path,
 * then returns successfully.
 *
 * This is an intentionally conservative MVP "redactor": it does not inspect or
 * rewrite a real heap dump stream. It suppresses the real dump entirely and
 * emits a sanitized placeholder artifact instead.
 *
 * Hot-path discipline: fixed path, stack buffers, stdio file write only, no JNI
 * or JVMTI calls from the replacement.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🎓 Educational sanitizer
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <cstdio>
#include <cstring>

using execute_fn_t = void (*)(void* self, int source, void* thread);

static jvmtiEnv*             g_jvmti = nullptr;
static hp::VtablePatch       g_patch;
static execute_fn_t          g_orig = nullptr;
static std::atomic<uint64_t> g_redacted{0};

static constexpr const char* kRedactedPath = "/tmp/redacted_heap.hprof";

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
    }
}

static void write_redacted_placeholder(uint64_t seq) {
    FILE* f = std::fopen(kRedactedPath, "wb");
    if (!f) {
        HP_ERR("heap-dump-redactor: could not open %s", kRedactedPath);
        return;
    }

    const char magic[] = "JAVA PROFILE 1.0.2";
    std::fwrite(magic, sizeof(magic), 1, f);  // includes null terminator

    const unsigned char id_size[4] = {0, 0, 0, 8};
    std::fwrite(id_size, sizeof(id_size), 1, f);

    const unsigned char ts[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    std::fwrite(ts, sizeof(ts), 1, f);

    char note[160];
    int n = std::snprintf(note, sizeof(note),
                          "REDACTED HEAP DUMP PLACEHOLDER seq=%llu path=%s\n",
                          (unsigned long long)seq, kRedactedPath);
    if (n > 0) std::fwrite(note, (size_t)n, 1, f);

    std::fclose(f);
}

static void replacement_execute(void* /*self*/, int source, void* /*thread*/) {
    uint64_t seq = g_redacted.fetch_add(1, std::memory_order_relaxed) + 1;
    write_redacted_placeholder(seq);
    std::fprintf(stderr,
                 "[heap-dump-redactor] redacted GC.heap_dump seq=%llu source=%s(%d)"
                 " — wrote sanitized placeholder to %s; real HPROF suppressed\n",
                 (unsigned long long)seq, source_name(source), source, kRedactedPath);
}

static jlong JNICALL n_redacted_requests(JNIEnv*, jclass) {
    return (jlong)g_redacted.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("redactedRequests"), const_cast<char*>("()J"), (void*)n_redacted_requests },
};

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
        return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_patch.revert();
    HP_INFO("heap-dump-redactor: patch reverted on VMDeath (%llu requests redacted)",
            (unsigned long long)g_redacted.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("heap-dump-redactor: no JVMTI env");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath      = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_patch.apply(hp::slots::HEAPDUMP_DCMD_EXECUTE, (void*)replacement_execute)) {
        HP_ERR("heap-dump-redactor: vtable patch failed");
        return JNI_ERR;
    }
    g_orig = (execute_fn_t)g_patch.orig_fn;
    (void)g_orig;
    HP_INFO("heap-dump-redactor: HeapDumpDCmd::execute patched — heap dump requests now produce sanitized placeholder output");
    return JNI_OK;
}