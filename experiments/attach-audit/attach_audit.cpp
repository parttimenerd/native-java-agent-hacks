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

#define ATTACH_AUDIT_COMMANDS(X)                                                                   \
    X(GC_RUN, "GC.run", "gcRun", SYSTEMGC_DCMD_EXECUTE)                                            \
    X(GC_HEAP_DUMP, "GC.heap_dump", "heapDump", HEAPDUMP_DCMD_EXECUTE)                             \
    X(THREAD_PRINT, "Thread.print", "threadPrint", THREADDUMP_DCMD_EXECUTE)                        \
    X(THREAD_DUMP_TO_FILE, "Thread.dump_to_file", "threadDumpToFile",                              \
      THREADDUMP_TO_FILE_DCMD_EXECUTE)                                                             \
    X(JFR_START, "JFR.start", "jfrStart", JFR_START_DCMD_EXECUTE)                                  \
    X(JFR_CONFIGURE, "JFR.configure", "jfrConfigure", JFR_CONFIGURE_DCMD_EXECUTE)                  \
    X(JFR_DUMP, "JFR.dump", "jfrDump", JFR_DUMP_DCMD_EXECUTE)                                      \
    X(JFR_STOP, "JFR.stop", "jfrStop", JFR_STOP_DCMD_EXECUTE)

enum CommandIndex {
#define ATTACH_AUDIT_ENUM(enum_name, label, summary_key, slot) CMD_##enum_name,
    ATTACH_AUDIT_COMMANDS(ATTACH_AUDIT_ENUM)
#undef ATTACH_AUDIT_ENUM
        CMD_COUNT
};

static hp::AgentContext g_ctx("attach-audit");
static jvmtiEnv* g_jvmti = nullptr;

static execute_fn_t g_orig[CMD_COUNT] = {};

static std::atomic<uint64_t> g_total{0};
static std::atomic<uint64_t> g_by_command[CMD_COUNT];
static std::atomic<uint64_t> g_by_source[3];
static std::atomic<bool> g_cleanup_done{false};

struct CommandBindingSpec {
    const char* label;
    const char* summary_key;
    const hp::SlotSpec* slot;
    execute_fn_t replacement;
};

static void audit_and_forward(CommandIndex cmd, execute_fn_t orig, void* self, int source,
                              void* thread);

template <CommandIndex Command>
static void replacement_command(void* self, int source, void* thread) {
    audit_and_forward(Command, g_orig[Command], self, source, thread);
}

#define ATTACH_AUDIT_REPLACEMENT(enum_name, label, summary_key, slot)                              \
    static void replacement_##enum_name(void* self, int source, void* thread) {                    \
        replacement_command<CMD_##enum_name>(self, source, thread);                                \
    }

ATTACH_AUDIT_COMMANDS(ATTACH_AUDIT_REPLACEMENT)

#undef ATTACH_AUDIT_REPLACEMENT

static const CommandBindingSpec kCommandBindings[] = {
#define ATTACH_AUDIT_BINDING(enum_name, label, summary_key, slot)                                  \
    {label, summary_key, &slot, replacement_##enum_name},
    ATTACH_AUDIT_COMMANDS(ATTACH_AUDIT_BINDING)
#undef ATTACH_AUDIT_BINDING
};

static_assert(sizeof(kCommandBindings) / sizeof(kCommandBindings[0]) == CMD_COUNT,
              "attach-audit command binding table must match CommandIndex enum");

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
    if (c < 0 || c >= CMD_COUNT) return "unknown";
    return kCommandBindings[c].label;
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

static bool install_patch(const CommandBindingSpec& binding, CommandIndex command) {
    auto& patch = g_ctx.patch_vtable<execute_fn_t>(*binding.slot, binding.replacement);
    if (!g_ctx.ok()) {
        HP_ERR("attach-audit: failed to patch %s", binding.label);
        return false;
    }
    g_orig[command] = patch.orig;
    return true;
}

static bool install_patches(const CommandBindingSpec* bindings, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (!install_patch(bindings[i], static_cast<CommandIndex>(i))) {
            return false;
        }
    }
    return true;
}

static jstring JNICALL n_audit_summary(JNIEnv* env, jclass) {
    char buf[512];
    int offset = std::snprintf(buf, sizeof(buf), "ATTACH-AUDIT total=%llu",
                               (unsigned long long)g_total.load(std::memory_order_relaxed));
    if (offset < 0 || offset >= static_cast<int>(sizeof(buf))) {
        return env->NewStringUTF("ATTACH-AUDIT format-error");
    }
    for (int i = 0; i < CMD_COUNT; ++i) {
        int written =
            std::snprintf(buf + offset, sizeof(buf) - static_cast<size_t>(offset), " %s=%llu",
                          kCommandBindings[i].summary_key,
                          (unsigned long long)g_by_command[i].load(std::memory_order_relaxed));
        if (written < 0 || written >= static_cast<int>(sizeof(buf) - static_cast<size_t>(offset))) {
            return env->NewStringUTF("ATTACH-AUDIT format-error");
        }
        offset += written;
    }
    std::snprintf(buf + offset, sizeof(buf) - static_cast<size_t>(offset),
                  " internal=%llu attach=%llu mbean=%llu",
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
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;
    g_ctx.revert_all();
    HP_INFO("attach-audit: reverted all patches on VMDeath (total=%llu)",
            (unsigned long long)g_total.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    g_total.store(0, std::memory_order_relaxed);
    g_cleanup_done.store(false, std::memory_order_relaxed);
    for (int i = 0; i < CMD_COUNT; i++)
        g_by_command[i].store(0, std::memory_order_relaxed);
    for (int i = 0; i < 3; i++)
        g_by_source[i].store(0, std::memory_order_relaxed);
    for (int i = 0; i < CMD_COUNT; i++)
        g_orig[i] = nullptr;

    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    if (!install_patches(kCommandBindings, sizeof(kCommandBindings) / sizeof(kCommandBindings[0])))
        return JNI_ERR;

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
