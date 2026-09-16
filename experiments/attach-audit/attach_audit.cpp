/*
 * attach-audit — audit selected operator-facing jcmd / attach diagnostic commands
 *
 * Patches several DCmd execute() entry points and forwards to the originals while
 * recording who asked (AttachAPI / MBean / Internal), when, and which command ran.
 * This is intentionally observation-only: command behavior and output are left
 * unchanged.
 *
 * Covered commands in this MVP:
 *   - GC.run
 *   - GC.heap_dump
 *   - Thread.print
 *   - Thread.dump_to_file
 *   - JFR.start
 *   - JFR.configure
 *   - JFR.dump
 *   - JFR.stop
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🙂 Good-karma observability
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <cstdio>
#include <cstring>

using execute_fn_t = void (*)(void* self, int source, void* thread);

enum CommandIndex {
    CMD_GC_RUN = 0,
    CMD_GC_HEAP_DUMP,
    CMD_THREAD_PRINT,
    CMD_THREAD_DUMP_TO_FILE,
    CMD_JFR_START,
    CMD_JFR_CONFIGURE,
    CMD_JFR_DUMP,
    CMD_JFR_STOP,
    CMD_COUNT
};

static jvmtiEnv* g_jvmti = nullptr;

static hp::VtablePatch g_gc_run_patch;
static hp::VtablePatch g_gc_heap_dump_patch;
static hp::VtablePatch g_thread_print_patch;
static hp::VtablePatch g_thread_dump_to_file_patch;
static hp::VtablePatch g_jfr_start_patch;
static hp::VtablePatch g_jfr_configure_patch;
static hp::VtablePatch g_jfr_dump_patch;
static hp::VtablePatch g_jfr_stop_patch;

static execute_fn_t g_orig_gc_run = nullptr;
static execute_fn_t g_orig_gc_heap_dump = nullptr;
static execute_fn_t g_orig_thread_print = nullptr;
static execute_fn_t g_orig_thread_dump_to_file = nullptr;
static execute_fn_t g_orig_jfr_start = nullptr;
static execute_fn_t g_orig_jfr_configure = nullptr;
static execute_fn_t g_orig_jfr_dump = nullptr;
static execute_fn_t g_orig_jfr_stop = nullptr;

static std::atomic<uint64_t> g_total{0};
static std::atomic<uint64_t> g_by_command[CMD_COUNT];
static std::atomic<uint64_t> g_by_source[3];

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
    }
}

static int source_index(int s) {
    switch (s) {
        case 1: return 0;
        case 2: return 1;
        case 4: return 2;
        default: return -1;
    }
}

static const char* command_name(CommandIndex c) {
    switch (c) {
        case CMD_GC_RUN: return "GC.run";
        case CMD_GC_HEAP_DUMP: return "GC.heap_dump";
        case CMD_THREAD_PRINT: return "Thread.print";
        case CMD_THREAD_DUMP_TO_FILE: return "Thread.dump_to_file";
        case CMD_JFR_START: return "JFR.start";
        case CMD_JFR_CONFIGURE: return "JFR.configure";
        case CMD_JFR_DUMP: return "JFR.dump";
        case CMD_JFR_STOP: return "JFR.stop";
        default: return "unknown";
    }
}

static void audit_and_forward(CommandIndex cmd, execute_fn_t orig,
                              void* self, int source, void* thread) {
    uint64_t seq = g_total.fetch_add(1, std::memory_order_relaxed) + 1;
    g_by_command[cmd].fetch_add(1, std::memory_order_relaxed);
    int si = source_index(source);
    if (si >= 0) g_by_source[si].fetch_add(1, std::memory_order_relaxed);

    std::fprintf(stderr,
                 "[attach-audit] seq=%llu cmd=%s source=%s(%d) phase=before\n",
                 (unsigned long long)seq, command_name(cmd), source_name(source), source);
    orig(self, source, thread);
    std::fprintf(stderr,
                 "[attach-audit] seq=%llu cmd=%s source=%s(%d) phase=after\n",
                 (unsigned long long)seq, command_name(cmd), source_name(source), source);
}

static void replacement_gc_run(void* self, int source, void* thread) {
    audit_and_forward(CMD_GC_RUN, g_orig_gc_run, self, source, thread);
}
static void replacement_gc_heap_dump(void* self, int source, void* thread) {
    audit_and_forward(CMD_GC_HEAP_DUMP, g_orig_gc_heap_dump, self, source, thread);
}
static void replacement_thread_print(void* self, int source, void* thread) {
    audit_and_forward(CMD_THREAD_PRINT, g_orig_thread_print, self, source, thread);
}
static void replacement_thread_dump_to_file(void* self, int source, void* thread) {
    audit_and_forward(CMD_THREAD_DUMP_TO_FILE, g_orig_thread_dump_to_file, self, source, thread);
}
static void replacement_jfr_start(void* self, int source, void* thread) {
    audit_and_forward(CMD_JFR_START, g_orig_jfr_start, self, source, thread);
}
static void replacement_jfr_configure(void* self, int source, void* thread) {
    audit_and_forward(CMD_JFR_CONFIGURE, g_orig_jfr_configure, self, source, thread);
}
static void replacement_jfr_dump(void* self, int source, void* thread) {
    audit_and_forward(CMD_JFR_DUMP, g_orig_jfr_dump, self, source, thread);
}
static void replacement_jfr_stop(void* self, int source, void* thread) {
    audit_and_forward(CMD_JFR_STOP, g_orig_jfr_stop, self, source, thread);
}

static jstring JNICALL n_audit_summary(JNIEnv* env, jclass) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "ATTACH-AUDIT total=%llu gcRun=%llu heapDump=%llu threadPrint=%llu threadDumpToFile=%llu jfrStart=%llu jfrConfigure=%llu jfrDump=%llu jfrStop=%llu internal=%llu attach=%llu mbean=%llu",
                  (unsigned long long)g_total.load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_GC_RUN].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_GC_HEAP_DUMP].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_THREAD_PRINT].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_THREAD_DUMP_TO_FILE].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_JFR_START].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_JFR_CONFIGURE].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_JFR_DUMP].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_command[CMD_JFR_STOP].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_source[0].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_source[1].load(std::memory_order_relaxed),
                  (unsigned long long)g_by_source[2].load(std::memory_order_relaxed));
    return env->NewStringUTF(buf);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("auditSummary"), const_cast<char*>("()Ljava/lang/String;"), (void*)n_audit_summary },
};

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_gc_run_patch.revert();
    g_gc_heap_dump_patch.revert();
    g_thread_print_patch.revert();
    g_thread_dump_to_file_patch.revert();
    g_jfr_start_patch.revert();
    g_jfr_configure_patch.revert();
    g_jfr_dump_patch.revert();
    g_jfr_stop_patch.revert();
    HP_INFO("attach-audit: reverted all patches on VMDeath (total=%llu)",
            (unsigned long long)g_total.load(std::memory_order_relaxed));
}

static bool apply_patch(hp::VtablePatch& patch, const hp::VtableSlot& slot,
                        void* replacement, execute_fn_t& out_orig, const char* what) {
    if (!patch.apply(slot, replacement)) {
        HP_ERR("attach-audit: failed to patch %s", what);
        return false;
    }
    out_orig = (execute_fn_t)patch.orig_fn;
    return true;
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    for (int i = 0; i < CMD_COUNT; i++) g_by_command[i].store(0, std::memory_order_relaxed);
    for (int i = 0; i < 3; i++) g_by_source[i].store(0, std::memory_order_relaxed);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("attach-audit: no JVMTI env");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!apply_patch(g_gc_run_patch, hp::slots::SYSTEMGC_DCMD_EXECUTE, (void*)replacement_gc_run, g_orig_gc_run, "GC.run") ||
        !apply_patch(g_gc_heap_dump_patch, hp::slots::HEAPDUMP_DCMD_EXECUTE, (void*)replacement_gc_heap_dump, g_orig_gc_heap_dump, "GC.heap_dump") ||
        !apply_patch(g_thread_print_patch, hp::slots::THREADDUMP_DCMD_EXECUTE, (void*)replacement_thread_print, g_orig_thread_print, "Thread.print") ||
        !apply_patch(g_thread_dump_to_file_patch, hp::slots::THREADDUMP_TO_FILE_DCMD_EXECUTE, (void*)replacement_thread_dump_to_file, g_orig_thread_dump_to_file, "Thread.dump_to_file") ||
        !apply_patch(g_jfr_start_patch, hp::slots::JFR_START_DCMD_EXECUTE, (void*)replacement_jfr_start, g_orig_jfr_start, "JFR.start") ||
        !apply_patch(g_jfr_configure_patch, hp::slots::JFR_CONFIGURE_DCMD_EXECUTE, (void*)replacement_jfr_configure, g_orig_jfr_configure, "JFR.configure") ||
        !apply_patch(g_jfr_dump_patch, hp::slots::JFR_DUMP_DCMD_EXECUTE, (void*)replacement_jfr_dump, g_orig_jfr_dump, "JFR.dump") ||
        !apply_patch(g_jfr_stop_patch, hp::slots::JFR_STOP_DCMD_EXECUTE, (void*)replacement_jfr_stop, g_orig_jfr_stop, "JFR.stop")) {
        on_vm_death(nullptr, nullptr);
        return JNI_ERR;
    }

    HP_INFO("attach-audit: patched selected DCmd execute() entry points for attach/jcmd auditing");
    return JNI_OK;
}