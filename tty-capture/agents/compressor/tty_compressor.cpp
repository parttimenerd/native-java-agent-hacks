/*
 * tty_compressor: JVMTI agent that intercepts JVM diagnostic output flowing
 * through the global `tty` stream (defaultStream) and writes it to a
 * gzip-compressed log file.
 *
 * Technique:
 *   1. Resolve the non-exported `_tty` symbol.
 *   2. Read the outputStream* it contains.
 *   3. Copy the instance vtable and replace defaultStream::write.
 *   4. Buffer intercepted writes and periodically flush them to gzip.
 *   5. Optionally forward writes to the original implementation.
 *
 * Verified on: SapMachine 11/17/21/25, aarch64/x86_64, macOS/Linux.
 *   defaultStream vtable slot 1 = write(const char*, size_t) on all tested builds.
 *
 * NOTE: HP_SLOT_ARGS uses `unsigned long` as the size_t equivalent.
 *   On macOS/Linux LP64 this matches. On Windows LLP64 it does not —
 *   verify the mangled symbol against `nm libjvm.dll` before claiming
 *   Windows support.
 *
 * Options (comma-separated, via -agentpath:...=<options>):
 *
 *   logdir=<path>           write a timestamped .gz file into this directory
 *   path=<path>             if the path ends in .gz, use it as the exact output
 *                           file; otherwise treat it as a directory
 *   file=<path>             alias for path=
 *   verbose                 log status messages and capture stats to stderr
 *   skip_original_write     capture output without forwarding it
 *   soft_install            continue loading even if the vtable hook fails
 *
 * Startup fails (JNI_ERR) on unknown or malformed options.
 *
 * Agent_OnAttach is supported: the agent can be loaded into a running JVM
 * via `jcmd <pid> JVMTI.agent_load`.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "agents/common/agent_common.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <string_view>

namespace {

using WriteFn = void (*)(void*, const char*, size_t);
using XlogWriteFn = void (*)(void*, const void*, const char*);

static constexpr std::string_view kAgent = "tty-compressor";

#define ERR(...) tty_agents::log_error(kAgent, __VA_ARGS__)
#define INFO(v, ...) tty_agents::log_info((v), kAgent, __VA_ARGS__)

// ── Configuration ─────────────────────────────────────────────────────────────

struct Config {
    std::filesystem::path path{"."};
    bool path_is_file = false;
    bool verbose = false;
    bool skip_original_write = false;
    bool soft_install = false;
    bool capture_ul = false;
};

static Config g_config;

// ── Global state ──────────────────────────────────────────────────────────────

static tty_agents::LogBuffer<> g_log;
static tty_agents::Stats g_stats;
static hp::InstanceVtablePatch g_patch;
static std::atomic<WriteFn> g_orig_write = nullptr;
static std::atomic_bool g_uninstalled = false;

static XlogWriteFn g_orig_xlog_stdout = nullptr;
static XlogWriteFn g_orig_xlog_stderr = nullptr;
static hp::VtablePatch<XlogWriteFn> g_patch_stdout;
static hp::VtablePatch<XlogWriteFn> g_patch_stderr;

// ── Hook ──────────────────────────────────────────────────────────────────────

void hooked_write(void* self, const char* str, size_t len) noexcept {
    g_stats.writes.fetch_add(1, std::memory_order_relaxed);
    g_stats.bytes.fetch_add(len, std::memory_order_relaxed);

    g_log.append({str, len});

    if (!g_config.skip_original_write)
        if (const auto orig = g_orig_write.load(std::memory_order_acquire)) orig(self, str, len);
}

// ── UL (Unified Logging) stdout/stderr hooks ──────────────────────────────────

static void hooked_xlog_write(void* self, const void* dec, const char* msg,
                              XlogWriteFn orig) noexcept {
    if (!g_config.skip_original_write && orig) orig(self, dec, msg);
    if (!msg) return;
    const size_t n = std::strlen(msg);
    g_stats.writes.fetch_add(1, std::memory_order_relaxed);
    g_stats.bytes.fetch_add(n, std::memory_order_relaxed);
    g_log.append({msg, n});
}

static void hooked_xlog_stdout(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stdout);
}
static void hooked_xlog_stderr(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stderr);
}

// ── Option parser ─────────────────────────────────────────────────────────────

static bool parse_options(const char* options) {
    if (!options || *options == '\0') return true;

    std::string_view input{options};

    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto option = input.substr(0, comma);

        if (option.starts_with("logdir=")) {
            const auto v = option.substr(7);
            if (v.empty()) {
                ERR("logdir= requires a non-empty path");
                return false;
            }
            g_config.path = v;
            g_config.path_is_file = false;

        } else if (option.starts_with("path=") || option.starts_with("file=")) {
            const auto v = option.substr(5);
            if (v.empty()) {
                ERR("path=/file= requires a non-empty value");
                return false;
            }
            g_config.path = v;
            g_config.path_is_file = tty_agents::has_gz_extension(g_config.path);

        } else if (option == "verbose") {
            g_config.verbose = true;

        } else if (option == "quiet") {
            // no-op: default is already non-verbose; accepted for compatibility

        } else if (option == "skip_original_write") {
            g_config.skip_original_write = true;

        } else if (option == "soft_install") {
            g_config.soft_install = true;

        } else if (option == "capture_ul") {
            g_config.capture_ul = true;

        } else if (!option.empty()) {
            ERR("unknown option '%.*s'", static_cast<int>(option.size()), option.data());
            return false;
        }

        if (comma == std::string_view::npos) break;
        input.remove_prefix(comma + 1);
    }

    return true;
}

// ── Install / uninstall ───────────────────────────────────────────────────────

static bool g_installed = false;

static bool install() {
    if (g_installed) return true;

    void* tty_symbol = hp::find_symbol("libjvm", hp::syms::tty);
    if (!tty_symbol) {
        ERR("_tty not found in libjvm");
        return false;
    }

    void* stream = *static_cast<void**>(tty_symbol);
    if (!stream) {
        ERR("_tty is null (stream not yet initialised)");
        return false;
    }

    void** vtable = *static_cast<void***>(stream);

    const int write_slot =
        hp::find_vtable_slot(HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));

    if (write_slot < 0) {
        ERR("could not find defaultStream::write slot "
            "(unsupported JVM version? use soft_install to continue anyway)");
        return false;
    }

    const auto class_vtable_name = hp::make_vtable_sym("defaultStream");
    auto** class_vtable = static_cast<void**>(hp::find_symbol("libjvm", class_vtable_name.c_str()));

    if (!class_vtable) {
        ERR("defaultStream vtable not found");
        return false;
    }

    if (vtable[write_slot] != class_vtable[2 + write_slot]) {
        ERR("defaultStream::write is already redirected "
            "(instance=%p, class=%p); refusing to chain",
            vtable[write_slot], class_vtable[2 + write_slot]);
        return false;
    }

    if (!g_patch.prepare(stream, HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long))) {
        ERR("failed to prepare vtable patch");
        return false;
    }

    const auto original = reinterpret_cast<WriteFn>(vtable[write_slot]);
    g_orig_write.store(original, std::memory_order_release);
    g_patch.patch_slot(write_slot, reinterpret_cast<void*>(hooked_write));
    g_patch.commit(stream);

    INFO(g_config.verbose, "installed hook at vtable slot %d (original=%p)", write_slot,
         reinterpret_cast<void*>(original));

    g_installed = true;

    if (g_config.capture_ul) {
        if (g_patch_stdout._init(
                HP_SLOT_INHERITED_ARGS(LogStdoutOutput, LogFileStreamOutput, write, LogDecorations),
                hooked_xlog_stdout))
            g_orig_xlog_stdout = g_patch_stdout.orig;
        else
            INFO(g_config.verbose, "LogStdoutOutput hook failed (UL stdout not captured)");

        if (g_patch_stderr._init(
                HP_SLOT_INHERITED_ARGS(LogStderrOutput, LogFileStreamOutput, write, LogDecorations),
                hooked_xlog_stderr))
            g_orig_xlog_stderr = g_patch_stderr.orig;
        else
            INFO(g_config.verbose, "LogStderrOutput hook failed (UL stderr not captured)");
    }

    return true;
}

static void uninstall() {
    if (g_uninstalled.exchange(true)) return;

    if (g_patch.is_active()) {
        g_patch.shutdown();
        g_orig_write.store(nullptr, std::memory_order_release);
    }

    g_patch_stdout.revert();
    g_patch_stderr.revert();
    g_orig_xlog_stdout = g_orig_xlog_stderr = nullptr;

    g_log.close();

    INFO(g_config.verbose, "captured %llu write(s), %llu bytes raw",
         static_cast<unsigned long long>(g_stats.writes.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_stats.bytes.load(std::memory_order_relaxed)));

    INFO(g_config.verbose, "patch reverted and log closed");
}

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    if (!install()) {
        if (!g_config.soft_install)
            ERR("hook installation failed — tty output will NOT be captured. "
                "Use soft_install option to suppress this error.");
        else
            INFO(g_config.verbose,
                 "hook installation failed (soft_install set — continuing without capture)");
    }
}

void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// ── Shared init (open log, get jvmti) ────────────────────────────────────────

static jint open_log_and_jvmti(JavaVM* vm, jvmtiEnv** out_jvmti) {
    std::optional<std::filesystem::path> log_path;
    if (g_config.path_is_file) {
        log_path = g_config.path;
    } else {
        log_path = tty_agents::make_log_path(g_config.path);
        if (!log_path) {
            ERR("could not determine log path");
            return JNI_ERR;
        }
    }

    INFO(g_config.verbose, "log file: %s", log_path->string().c_str());

    if (!g_log.open(*log_path)) {
        ERR("failed to open log");
        return JNI_ERR;
    }

    if (vm->GetEnv(reinterpret_cast<void**>(out_jvmti), JVMTI_VERSION_1_2) != JNI_OK ||
        !*out_jvmti) {
        ERR("GetEnv failed");
        g_log.close();
        return JNI_ERR;
    }
    return JNI_OK;
}

} // namespace

// ── Agent entry points ────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    if (!parse_options(options)) return JNI_ERR;

    // Sync hotpatch log level with our verbose flag.
    hp::g_log_level = g_config.verbose ? 1 : 0;

    jvmtiEnv* jvmti = nullptr;
    if (open_log_and_jvmti(vm, &jvmti) != JNI_OK) return JNI_ERR;

    // Attempt early install: _tty may already be set (e.g. JVM emits
    // PrintCompilation output before VMInit fires).  If _tty is null we fall
    // through silently and retry in cb_vm_init.
    {
        void* sym = hp::find_symbol("libjvm", hp::syms::tty);
        if (sym && *static_cast<void**>(sym)) {
            (void)install(); // best-effort; errors logged inside install()
        }
    }

    jvmtiEventCallbacks callbacks{};
    callbacks.VMInit = cb_vm_init; // fallback if early install failed
    callbacks.VMDeath = cb_vm_death;

    if (!hp::setup_events(jvmti, "tty-compressor", callbacks,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH})) {
        ERR("failed to install JVMTI event callbacks");
        g_log.close();
        return JNI_ERR;
    }

    return JNI_OK;
}

JNIEXPORT jint JNICALL Agent_OnAttach(JavaVM* vm, char* options, void*) {
    if (!parse_options(options)) return JNI_ERR;

    hp::g_log_level = g_config.verbose ? 1 : 0;

    jvmtiEnv* jvmti = nullptr;
    if (open_log_and_jvmti(vm, &jvmti) != JNI_OK) return JNI_ERR;

    // VMInit has already fired — install the hook immediately.
    if (!install()) {
        if (!g_config.soft_install) {
            ERR("hook installation failed on attach");
            g_log.close();
            return JNI_ERR;
        }
        INFO(g_config.verbose,
             "hook installation failed (soft_install — attach continues without capture)");
    }

    jvmtiEventCallbacks callbacks{};
    callbacks.VMDeath = cb_vm_death;

    if (!hp::setup_events(jvmti, "tty-compressor", callbacks, {JVMTI_EVENT_VM_DEATH})) {
        ERR("failed to install VMDeath callback on attach");
        uninstall();
        return JNI_ERR;
    }

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
