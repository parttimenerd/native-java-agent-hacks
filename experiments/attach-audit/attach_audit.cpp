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

#include <jvmti.h>
#include <jni.h>

#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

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

static hp::AgentContext g_ctx("attach-audit");
static jvmtiEnv* g_jvmti = nullptr;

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

static int source_index(int s) {
    switch (s) {
    case 1:
        return 0;
    case 2:
        return 1;
    case 4:
        return 2;
    default:
        return -1;
    }
}

static const char* command_name(CommandIndex c) {
    switch (c) {
    case CMD_GC_RUN:
        return "GC.run";
    case CMD_GC_HEAP_DUMP:
        return "GC.heap_dump";
    case CMD_THREAD_PRINT:
        return "Thread.print";
    case CMD_THREAD_DUMP_TO_FILE:
        return "Thread.dump_to_file";
    case CMD_JFR_START:
        return "JFR.start";
    case CMD_JFR_CONFIGURE:
        return "JFR.configure";
    case CMD_JFR_DUMP:
        return "JFR.dump";
    case CMD_JFR_STOP:
        return "JFR.stop";
    default:
        return "unknown";
    }
}

static void audit_and_forward(CommandIndex cmd, execute_fn_t orig, void* self, int source,
                              void* thread) {
    uint64_t seq = g_total.fetch_add(1, std::memory_order_relaxed) + 1;
    g_by_command[cmd].fetch_add(1, std::memory_order_relaxed);
    int si = source_index(source);
    if (si >= 0) g_by_source[si].fetch_add(1, std::memory_order_relaxed);

    std::fprintf(stderr, "[attach-audit] seq=%llu cmd=%s source=%s(%d) phase=before\n",
                 (unsigned long long)seq, command_name(cmd), source_name(source), source);
    orig(self, source, thread);
    std::fprintf(stderr, "[attach-audit] seq=%llu cmd=%s source=%s(%d) phase=after\n",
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
    std::snprintf(
        buf, sizeof(buf),
        "ATTACH-AUDIT total=%llu gcRun=%llu heapDump=%llu threadPrint=%llu threadDumpToFile=%llu "
        "jfrStart=%llu jfrConfigure=%llu jfrDump=%llu jfrStop=%llu internal=%llu attach=%llu "
        "mbean=%llu",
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
    {const_cast<char*>("auditSummary"), const_cast<char*>("()Ljava/lang/String;"),
     (void*)n_audit_summary},
};

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
    HP_INFO("attach-audit: reverted all patches on VMDeath (total=%llu)",
            (unsigned long long)g_total.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    for (int i = 0; i < CMD_COUNT; i++)
        g_by_command[i].store(0, std::memory_order_relaxed);
    for (int i = 0; i < 3; i++)
        g_by_source[i].store(0, std::memory_order_relaxed);

    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& p0 = g_ctx.patch_vtable<execute_fn_t>(
        SYSTEMGC_DCMD_EXECUTE.lib, SYSTEMGC_DCMD_EXECUTE.vtable_sym,
        SYSTEMGC_DCMD_EXECUTE.method_sym, replacement_gc_run);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_gc_run = p0.orig;

    auto& p1 = g_ctx.patch_vtable<execute_fn_t>(
        HEAPDUMP_DCMD_EXECUTE.lib, HEAPDUMP_DCMD_EXECUTE.vtable_sym,
        HEAPDUMP_DCMD_EXECUTE.method_sym, replacement_gc_heap_dump);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_gc_heap_dump = p1.orig;

    auto& p2 = g_ctx.patch_vtable<execute_fn_t>(
        THREADDUMP_DCMD_EXECUTE.lib, THREADDUMP_DCMD_EXECUTE.vtable_sym,
        THREADDUMP_DCMD_EXECUTE.method_sym, replacement_thread_print);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_thread_print = p2.orig;

    auto& p3 = g_ctx.patch_vtable<execute_fn_t>(
        THREADDUMP_TO_FILE_DCMD_EXECUTE.lib, THREADDUMP_TO_FILE_DCMD_EXECUTE.vtable_sym,
        THREADDUMP_TO_FILE_DCMD_EXECUTE.method_sym, replacement_thread_dump_to_file);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_thread_dump_to_file = p3.orig;

    auto& p4 = g_ctx.patch_vtable<execute_fn_t>(
        JFR_START_DCMD_EXECUTE.lib, JFR_START_DCMD_EXECUTE.vtable_sym,
        JFR_START_DCMD_EXECUTE.method_sym, replacement_jfr_start);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_jfr_start = p4.orig;

    auto& p5 = g_ctx.patch_vtable<execute_fn_t>(
        JFR_CONFIGURE_DCMD_EXECUTE.lib, JFR_CONFIGURE_DCMD_EXECUTE.vtable_sym,
        JFR_CONFIGURE_DCMD_EXECUTE.method_sym, replacement_jfr_configure);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_jfr_configure = p5.orig;

    auto& p6 = g_ctx.patch_vtable<execute_fn_t>(
        JFR_DUMP_DCMD_EXECUTE.lib, JFR_DUMP_DCMD_EXECUTE.vtable_sym,
        JFR_DUMP_DCMD_EXECUTE.method_sym, replacement_jfr_dump);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_jfr_dump = p6.orig;

    auto& p7 = g_ctx.patch_vtable<execute_fn_t>(
        JFR_STOP_DCMD_EXECUTE.lib, JFR_STOP_DCMD_EXECUTE.vtable_sym,
        JFR_STOP_DCMD_EXECUTE.method_sym, replacement_jfr_stop);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig_jfr_stop = p7.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);

    HP_INFO("attach-audit: patched selected DCmd execute() entry points for attach/jcmd auditing");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
