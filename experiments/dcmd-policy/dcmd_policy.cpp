/*
 * dcmd-policy — unified policy layer for operator-facing jcmd / attach commands
 *
 * One agent, one X-macro command table, per-command policies:
 *
 *   -agentpath:libdcmd_policy=system_gc=rate-limit:60000,heap_dump=refuse,jfr_start=audit
 *
 * Policies per command:
 *   allow           forward, count only
 *   audit           forward, count, log before/after with request source
 *   refuse          count + log, never forward (no side effects, jcmd still gets a reply)
 *   rate-limit:<ms> allow at most one execution per window; repeats are refused
 *
 * Commands not mentioned in the agent options are left completely untouched
 * (their vtable slots are not even patched).
 *
 * All DCmd::execute(DCmdSource, JavaThread*) overrides share one C++
 * signature, so one template replacement per command (instantiated from the
 * X-macro table) funnels into policy_dispatch().  execute() runs on the
 * attach-listener / MBean / JFR caller thread with no VM lock held, so
 * logging from the hook with fprintf is safe there.
 *
 * Supersedes: heap-dump-policy-guard, thread-dump-to-file-guard,
 * jfr-start-policy-guard and explicit-gc-rate-limiter.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🛡️ Good-karma policy guard
 */

#include <jvmti.h>
#include <jni.h>

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

using execute_fn_t = void (*)(void* self, int source, void* thread);

#define DCMD_POLICY_COMMANDS(X)                                                                    \
    X(SYSTEM_GC, "system_gc", "GC.run", SYSTEMGC_DCMD_EXECUTE)                                     \
    X(HEAP_DUMP, "heap_dump", "GC.heap_dump", HEAPDUMP_DCMD_EXECUTE)                               \
    X(THREAD_DUMP, "thread_dump", "Thread.print", THREADDUMP_DCMD_EXECUTE)                         \
    X(THREAD_DUMP_TO_FILE, "thread_dump_to_file", "Thread.dump_to_file",                           \
      THREADDUMP_TO_FILE_DCMD_EXECUTE)                                                             \
    X(JFR_START, "jfr_start", "JFR.start", JFR_START_DCMD_EXECUTE)                                 \
    X(JFR_STOP, "jfr_stop", "JFR.stop", JFR_STOP_DCMD_EXECUTE)                                     \
    X(JFR_DUMP, "jfr_dump", "JFR.dump", JFR_DUMP_DCMD_EXECUTE)                                     \
    X(JFR_CONFIGURE, "jfr_configure", "JFR.configure", JFR_CONFIGURE_DCMD_EXECUTE)

enum CommandIndex {
#define DCMD_POLICY_ENUM(enum_name, cfg_name, label, slot) CMD_##enum_name,
    DCMD_POLICY_COMMANDS(DCMD_POLICY_ENUM)
#undef DCMD_POLICY_ENUM
        CMD_COUNT
};

enum Policy : uint8_t { POLICY_ALLOW, POLICY_AUDIT, POLICY_REFUSE, POLICY_RATE_LIMIT };

static hp::AgentContext g_ctx("dcmd-policy");
static jvmtiEnv* g_jvmti = nullptr;

struct CommandState {
    std::atomic<bool> configured{false};
    std::atomic<Policy> policy{POLICY_ALLOW};
    std::atomic<uint64_t> window_ms{0};
    std::atomic<uint64_t> next_allowed_ms{0};
    std::atomic<uint64_t> allowed{0};
    std::atomic<uint64_t> blocked{0};
};

static CommandState g_state[CMD_COUNT];
static execute_fn_t g_orig[CMD_COUNT] = {};
static std::atomic<bool> g_cleanup_done{false};
// Caller-source histogram over all configured commands, indexed by
// SourceBucket — the observability attach-audit used to provide.
static std::array<std::atomic<uint64_t>, 4> g_source = {};

struct CommandBindingSpec {
    const char* cfg_name;
    const char* label;
    const hp::SlotSpec* slot;
    execute_fn_t replacement;
};

static void policy_dispatch(CommandIndex cmd, void* self, int source, void* thread);

// One distinct function per command (each vtable slot needs its own address
// so the dispatcher knows which command fired).
template <CommandIndex Command>
static void replacement_command(void* self, int source, void* thread) {
    policy_dispatch(Command, self, source, thread);
}

static const CommandBindingSpec kCommandBindings[] = {
#define DCMD_POLICY_BINDING(enum_name, cfg_name, label, slot)                                      \
    {cfg_name, label, &slot, replacement_command<CMD_##enum_name>},
    DCMD_POLICY_COMMANDS(DCMD_POLICY_BINDING)
#undef DCMD_POLICY_BINDING
};

static_assert(sizeof(kCommandBindings) / sizeof(kCommandBindings[0]) == CMD_COUNT,
              "dcmd-policy command binding table must match CommandIndex enum");

// DCmdSource values (diagnosticFramework.hpp) and the g_source histogram
// bucket each one is counted in.
enum DCmdSourceValue { SRC_INTERNAL = 1, SRC_ATTACH_API = 2, SRC_MBEAN = 4 };
enum SourceBucket { BUCKET_ATTACH, BUCKET_MBEAN, BUCKET_INTERNAL, BUCKET_OTHER };

static const char* source_name(int s) {
    switch (s) {
    case SRC_INTERNAL:
        return "Internal";
    case SRC_ATTACH_API:
        return "AttachAPI";
    case SRC_MBEAN:
        return "MBean";
    default:
        return "Unknown";
    }
}

static SourceBucket source_bucket(int s) {
    switch (s) {
    case SRC_ATTACH_API:
        return BUCKET_ATTACH;
    case SRC_MBEAN:
        return BUCKET_MBEAN;
    case SRC_INTERNAL:
        return BUCKET_INTERNAL;
    default:
        return BUCKET_OTHER;
    }
}

static const char* policy_name(Policy p) {
    switch (p) {
    case POLICY_ALLOW:
        return "allow";
    case POLICY_AUDIT:
        return "audit";
    case POLICY_REFUSE:
        return "refuse";
    case POLICY_RATE_LIMIT:
        return "rate-limit";
    }
    return "?";
}

static uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/* ── option parsing: name=policy[,name=policy,...] ──────────────────────────── */

// Strict token matching: policy tokens must match exactly ("rate-limit" or
// "rate-limit:<ms>"). A typo like "refuse2" or "audi" must not silently
// become an enforcement policy.
static bool parse_policy(CommandState& state, const char* spec, const char* value) {
    if (strcmp(value, "allow") == 0) {
        state.policy.store(POLICY_ALLOW, std::memory_order_relaxed);
    } else if (strcmp(value, "audit") == 0) {
        state.policy.store(POLICY_AUDIT, std::memory_order_relaxed);
    } else if (strcmp(value, "refuse") == 0) {
        state.policy.store(POLICY_REFUSE, std::memory_order_relaxed);
    } else if (strncmp(value, "rate-limit", 10) == 0 && (value[10] == '\0' || value[10] == ':')) {
        state.policy.store(POLICY_RATE_LIMIT, std::memory_order_relaxed);
        uint64_t ms = 60000;
        if (value[10] == ':') {
            const char* num = value + 11;
            char* end = nullptr;
            // Reject a leading '-' explicitly: strtoull would otherwise parse the
            // sign and wrap a negative window to a huge positive one.
            unsigned long long v = 0;
            if (*num != '-') v = strtoull(num, &end, 10);
            if (*num == '-' || end == num || *end != '\0' || v == 0) {
                HP_ERR("dcmd-policy: invalid rate-limit window '%s' for %s — ignoring command",
                       value, spec);
                return false;
            }
            ms = (uint64_t)v;
        }
        state.window_ms.store(ms, std::memory_order_relaxed);
    } else {
        HP_ERR("dcmd-policy: unknown policy '%s' for %s — ignoring command", value, spec);
        return false;
    }
    return true;
}

static void parse_one_option(CommandState& state, const char* cfg_name, const char* spec,
                             const char* value) {
    if (!parse_policy(state, spec, value)) return;
    state.configured.store(true, std::memory_order_relaxed);
    Policy policy = state.policy.load(std::memory_order_relaxed);
    if (policy == POLICY_RATE_LIMIT)
        HP_INFO("dcmd-policy: %-20s (%s) policy=rate-limit window_ms=%llu", cfg_name, spec,
                (unsigned long long)state.window_ms.load(std::memory_order_relaxed));
    else
        HP_INFO("dcmd-policy: %-20s (%s) policy=%s", cfg_name, spec, policy_name(policy));
}

static void parse_options(const char* options) {
    if (!options) return;
    const char* p = options;
    while (*p) {
        const char* comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char token[128];
        if (len >= sizeof(token)) len = sizeof(token) - 1;
        memcpy(token, p, len);
        token[len] = '\0';
        p = comma ? comma + 1 : p + strlen(p);

        char* eq = strchr(token, '=');
        if (!eq) continue; // e.g. "quiet" / "verbose" log-level tokens
        *eq = '\0';
        bool known = false;
        for (int i = 0; i < CMD_COUNT; ++i) {
            if (strcmp(token, kCommandBindings[i].cfg_name) == 0) {
                parse_one_option(g_state[i], kCommandBindings[i].cfg_name,
                                 kCommandBindings[i].label, eq + 1);
                known = true;
            }
        }
        if (!known) HP_ERR("dcmd-policy: unknown command name '%s' in options — ignored", token);
    }
}

/* ── dispatch ───────────────────────────────────────────────────────────────── */

static void policy_dispatch(CommandIndex cmd, void* self, int source, void* thread) {
    CommandState& st = g_state[cmd];
    execute_fn_t orig = g_orig[cmd];
    g_source[source_bucket(source)].fetch_add(1, std::memory_order_relaxed);
    switch (st.policy.load(std::memory_order_relaxed)) {
    case POLICY_AUDIT: {
        uint64_t seq = st.allowed.fetch_add(1, std::memory_order_relaxed) + 1;
        std::fprintf(stderr, "[dcmd-policy] audit %s seq=%llu source=%s(%d) phase=before\n",
                     kCommandBindings[cmd].label, (unsigned long long)seq, source_name(source),
                     source);
        orig(self, source, thread);
        std::fprintf(stderr, "[dcmd-policy] audit %s seq=%llu source=%s(%d) phase=after\n",
                     kCommandBindings[cmd].label, (unsigned long long)seq, source_name(source),
                     source);
        return;
    }
    case POLICY_REFUSE: {
        uint64_t seq = st.blocked.fetch_add(1, std::memory_order_relaxed) + 1;
        std::fprintf(
            stderr, "[dcmd-policy] refused %s seq=%llu source=%s(%d) — refused by policy\n",
            kCommandBindings[cmd].label, (unsigned long long)seq, source_name(source), source);
        return;
    }
    case POLICY_RATE_LIMIT: {
        const uint64_t window = st.window_ms.load(std::memory_order_relaxed);
        const uint64_t now = now_ms();
        while (true) {
            uint64_t allowed_at = st.next_allowed_ms.load(std::memory_order_relaxed);
            if (now < allowed_at) {
                uint64_t seq = st.blocked.fetch_add(1, std::memory_order_relaxed) + 1;
                std::fprintf(stderr,
                             "[dcmd-policy] rate-limit %s seq=%llu source=%s(%d) blocked, "
                             "window_remaining_ms=%llu\n",
                             kCommandBindings[cmd].label, (unsigned long long)seq,
                             source_name(source), source, (unsigned long long)(allowed_at - now));
                return;
            }
            if (st.next_allowed_ms.compare_exchange_weak(allowed_at, now + window,
                                                         std::memory_order_relaxed,
                                                         std::memory_order_relaxed)) {
                st.allowed.fetch_add(1, std::memory_order_relaxed);
                orig(self, source, thread);
                return;
            }
        }
    }
    case POLICY_ALLOW:
    default:
        st.allowed.fetch_add(1, std::memory_order_relaxed);
        orig(self, source, thread);
        return;
    }
}

static bool install_patches() {
    for (int i = 0; i < CMD_COUNT; ++i) {
        if (!g_state[i].configured.load(std::memory_order_relaxed)) continue;
        auto& patch = g_ctx.patch_vtable<execute_fn_t>(*kCommandBindings[i].slot,
                                                       kCommandBindings[i].replacement);
        if (!g_ctx.ok()) {
            // Patches 0..i-1 are already live.  Agent_OnLoad returns JNI_ERR
            // on failure, which means no VMDeath callback ever gets
            // registered — without an explicit rollback the JVM would keep
            // running with half-patched commands and no cleanup path.
            HP_ERR("dcmd-policy: failed to patch %s — rolling back earlier patches",
                   kCommandBindings[i].label);
            g_ctx.shutdown();
            return false;
        }
        g_orig[i] = patch.orig;
    }
    return true;
}

/* ── Java bridge ────────────────────────────────────────────────────────────── */

static jstring JNICALL n_policy_summary(JNIEnv* env, jclass) {
    char buf[640];
    int offset = std::snprintf(buf, sizeof(buf), "DCMD-POLICY");
    uint64_t total_allowed = 0, total_blocked = 0;
    for (int i = 0; i < CMD_COUNT; ++i) {
        if (!g_state[i].configured.load(std::memory_order_relaxed)) continue;
        uint64_t a = g_state[i].allowed.load(std::memory_order_relaxed);
        uint64_t b = g_state[i].blocked.load(std::memory_order_relaxed);
        total_allowed += a;
        total_blocked += b;
        int written = std::snprintf(buf + offset, sizeof(buf) - (size_t)offset, " %s=%llu/%llu",
                                    kCommandBindings[i].cfg_name, (unsigned long long)a,
                                    (unsigned long long)b);
        if (written < 0 || written >= (int)(sizeof(buf) - (size_t)offset))
            return env->NewStringUTF("DCMD-POLICY format-error");
        offset += written;
    }
    offset +=
        std::snprintf(buf + offset, sizeof(buf) - (size_t)offset, " allowed=%llu blocked=%llu",
                      (unsigned long long)total_allowed, (unsigned long long)total_blocked);
    std::snprintf(buf + offset, sizeof(buf) - (size_t)offset,
                  " src_attach=%llu src_mbean=%llu src_internal=%llu src_other=%llu",
                  (unsigned long long)g_source[BUCKET_ATTACH].load(std::memory_order_relaxed),
                  (unsigned long long)g_source[BUCKET_MBEAN].load(std::memory_order_relaxed),
                  (unsigned long long)g_source[BUCKET_INTERNAL].load(std::memory_order_relaxed),
                  (unsigned long long)g_source[BUCKET_OTHER].load(std::memory_order_relaxed));
    return env->NewStringUTF(buf);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("policySummary"), const_cast<char*>("()Ljava/lang/String;"),
     (void*)n_policy_summary},
};

static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void print_summary_stderr() {
    std::fprintf(stderr, "[dcmd-policy] final counters:");
    for (int i = 0; i < CMD_COUNT; ++i) {
        if (!g_state[i].configured.load(std::memory_order_relaxed)) continue;
        std::fprintf(stderr, " %s=%llu/%llu", kCommandBindings[i].cfg_name,
                     (unsigned long long)g_state[i].allowed.load(std::memory_order_relaxed),
                     (unsigned long long)g_state[i].blocked.load(std::memory_order_relaxed));
    }
    std::fprintf(stderr, " | by-source: attach=%llu mbean=%llu internal=%llu other=%llu\n",
                 (unsigned long long)g_source[BUCKET_ATTACH].load(std::memory_order_relaxed),
                 (unsigned long long)g_source[BUCKET_MBEAN].load(std::memory_order_relaxed),
                 (unsigned long long)g_source[BUCKET_INTERNAL].load(std::memory_order_relaxed),
                 (unsigned long long)g_source[BUCKET_OTHER].load(std::memory_order_relaxed));
}

static void cleanup_agent(const char* reason) {
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;
    g_ctx.shutdown();
    print_summary_stderr();
    HP_INFO("dcmd-policy: reverted all patches on %s", reason);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup_agent("VMDeath");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    g_cleanup_done.store(false, std::memory_order_relaxed);

    hp::g_log_level = hp::parse_log_level(options);
    parse_options(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    if (!install_patches()) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    if (!hp::setup_events(g_jvmti, "dcmd-policy", cbs,
                          {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE})) {
        g_ctx.shutdown(); // no VMDeath callback will ever run to undo the patches
        return JNI_ERR;
    }

    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup_agent("Agent_OnUnload");
}
