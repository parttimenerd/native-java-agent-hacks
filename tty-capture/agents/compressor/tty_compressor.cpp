/*
 * tty_compressor: capture everything HotSpot prints through its internal
 * `tty` stream (PrintCompilation, deopt notices, SIGQUIT thread dumps, ...)
 * into a gzip file, optionally together with -Xlog stdout/stderr output.
 *
 * Technique (see agents/common/agent_common.h):
 *   1. Resolve the private `_tty` symbol and per-instance-swap the vtable of
 *      the defaultStream it points to (hp::InstanceVtablePatch), replacing
 *      defaultStream::write with hooked_tty_write.
 *   2. The hook copies each write into a fixed 64 KiB LogBuffer (gzip-flushed
 *      when full) and forwards it to the original write unless
 *      skip_original_write is set.
 *   3. capture_ul additionally patches LogStdoutOutput/LogStderrOutput::write.
 *   4. VMDeath / Agent_OnUnload revert every patch and close the gzip file.
 *      A run that captured nothing leaves no file behind.
 *
 * Options (comma-separated, -agentpath:libtty_compressor.so=<options>):
 *   logdir=<dir>          write <dir>/log_file_<YYYYMMDD_HHMMSS>_<pid>.gz (default: cwd)
 *   path=<file.gz|dir>    exact output file if it ends in .gz, else a directory
 *   file=<...>            alias for path=
 *   verbose               extra lifecycle messages + stats on stderr
 *   quiet                 suppress the one startup and one exit status line
 *   skip_original_write   capture only — the console no longer sees tty output
 *   soft_install          a failed hook is reported only in verbose mode
 *   capture_ul            also capture -Xlog output written to stdout/stderr
 * Unknown, misplaced or empty-valued options fail startup (JNI_ERR).
 *
 * Load at startup (-agentpath) or into a running JVM:
 *   jcmd <pid> JVMTI.agent_load /abs/path/libtty_compressor.so logdir=/tmp
 *
 * Verified on: SapMachine/OpenJDK 25 aarch64 macOS Sequoia, x86_64 Linux.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "agents/common/agent_common.h"

#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <cstring>
#include <string_view>

namespace {

constexpr std::string_view kAgent = "tty-compressor";
constexpr std::string_view kTag = "compressor"; // prefix of the status lines

#define ERR(...) tty_agents::log_error(kAgent, __VA_ARGS__)
#define INFO(...) tty_agents::log_info(g_opts.verbose, kAgent, __VA_ARGS__)

tty_agents::Options g_opts;
tty_agents::LogBuffer<> g_log;
tty_agents::Stats g_stats;

hp::InstanceVtablePatch g_tty_patch;
std::atomic<tty_agents::TtyWriteFn> g_orig_tty_write{nullptr};
tty_agents::UlHooks g_ul;
tty_agents::UlDecorations g_dec;
std::filesystem::path g_log_path; // announced at startup and exit

bool g_loaded = false; // Agent_OnLoad/OnAttach succeeded once (see already_loaded)
bool g_install_attempted = false;
bool g_installed = false;
std::atomic_bool g_uninstalled{false};

// ── Hooks (hot path: fixed buffers + atomics only) ────────────────────────────

void hooked_tty_write(void* self, const char* str, size_t len) noexcept {
    g_stats.count_text(str, len);
    g_log.append({str, len});
    if (g_opts.skip_original_write) return;
    if (const auto orig = g_orig_tty_write.load(std::memory_order_acquire)) orig(self, str, len);
}

void on_ul_write(tty_agents::UlWriteFn orig, void* self, const void* decorations,
                 const char* msg) noexcept {
    if (!g_opts.skip_original_write && orig) orig(self, decorations, msg);
    if (!msg) return;
    const size_t len = std::strlen(msg);
    g_stats.count(len, 1);
    // UL passes the bare message: re-add "[uptime][level][tags] " and the newline.
    tty_agents::emit_ul_line(g_dec, decorations, msg, len,
                             [](const char* s, size_t n) { g_log.append({s, n}); });
}
void hooked_ul_stdout(void* self, const void* d, const char* msg) noexcept {
    on_ul_write(g_ul.out.orig, self, d, msg);
}
void hooked_ul_stderr(void* self, const void* d, const char* msg) noexcept {
    on_ul_write(g_ul.err.orig, self, d, msg);
}

// ── Install / uninstall ───────────────────────────────────────────────────────

// Hooks tty (and UL if requested). Tried at most once: every failure except
// "tty not initialised yet" (handled by the caller) is permanent.
bool install() {
    if (g_install_attempted) return g_installed;
    g_install_attempted = true;

    int slot = -1;
    const auto r =
        tty_agents::install_tty_hook(g_tty_patch, hooked_tty_write, g_orig_tty_write, &slot);
    if (r != tty_agents::TtyHookResult::kInstalled) {
        if (g_opts.soft_install)
            INFO("tty hook not installed: %s (soft_install: continuing)", tty_agents::describe(r));
        else
            ERR("tty hook not installed: %s — tty output will NOT be captured "
                "(add soft_install to silence this)",
                tty_agents::describe(r));
        return false;
    }
    INFO("hooked defaultStream::write (vtable slot %d)", slot);

    if (g_opts.capture_ul) {
        g_dec.resolve();
        if (!g_dec.available())
            INFO("LogDecorations::decoration not resolved — UL lines are captured undecorated");
        g_ul.install(hooked_ul_stdout, hooked_ul_stderr, g_opts.verbose, kAgent);
    }

    g_installed = true;
    return true;
}

// Shared cleanup for VMDeath and Agent_OnUnload; runs once.
void uninstall() {
    if (g_uninstalled.exchange(true)) return;

    if (g_tty_patch.is_active()) g_tty_patch.shutdown();
    g_orig_tty_write.store(nullptr, std::memory_order_release);
    g_ul.revert();

    const auto written = g_log.close();

    INFO("captured %llu write(s), %llu bytes raw",
         static_cast<unsigned long long>(g_stats.writes.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_stats.bytes.load(std::memory_order_relaxed)));
    if (written.empty())
        tty_agents::log_notice(g_opts.quiet, kTag, "nothing captured, no file written");
    else
        tty_agents::log_notice(g_opts.quiet, kTag, "captured %llu lines / %llu bytes → %s",
                               static_cast<unsigned long long>(g_stats.lines.load()),
                               static_cast<unsigned long long>(g_stats.bytes.load()),
                               written.string().c_str());
    INFO("patch reverted and log closed");
}

// ── JVMTI ─────────────────────────────────────────────────────────────────────

void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    install();
}

void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// Common to OnLoad and OnAttach: parse options, open the output file, get JVMTI.
jvmtiEnv* init_agent(JavaVM* vm, char* options) {
    if (!tty_agents::parse_options(options, g_opts, tty_agents::kLogFileOptions, kAgent))
        return nullptr;
    hp::g_log_level = g_opts.verbose ? 1 : 0;

    const auto log_path = tty_agents::resolve_log_path(g_opts);
    if (!log_path) {
        ERR("could not build a log file name");
        return nullptr;
    }
    INFO("log file: %s", log_path->string().c_str());
    if (!g_log.open(*log_path)) return nullptr;
    g_log_path = *log_path;

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        ERR("GetEnv(JVMTI) failed");
        g_log.close();
        return nullptr;
    }
    return jvmti;
}

} // namespace

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    if (tty_agents::already_loaded(g_loaded, kAgent)) return JNI_OK;
    jvmtiEnv* jvmti = init_agent(vm, options);
    if (!jvmti) return JNI_ERR;

    // tty usually exists already at OnLoad; hooking now also captures output
    // printed before VMInit. Otherwise VMInit installs the hook.
    if (tty_agents::tty_initialised()) install();

    jvmtiEventCallbacks callbacks{};
    callbacks.VMInit = cb_vm_init;
    callbacks.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "tty-compressor", callbacks,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH})) {
        uninstall();
        return JNI_ERR;
    }
    g_loaded = true;
    tty_agents::log_notice(g_opts.quiet, kTag, "capturing tty → %s%s", g_log_path.c_str(),
                           g_opts.capture_ul ? " (+ UL output)" : "");
    return JNI_OK;
}

JNIEXPORT jint JNICALL Agent_OnAttach(JavaVM* vm, char* options, void*) {
    if (tty_agents::already_loaded(g_loaded, kAgent)) return JNI_OK;
    jvmtiEnv* jvmti = init_agent(vm, options);
    if (!jvmti) return JNI_ERR;

    // VMInit has already fired — install now.
    if (!install() && !g_opts.soft_install) {
        uninstall();
        return JNI_ERR;
    }

    jvmtiEventCallbacks callbacks{};
    callbacks.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "tty-compressor", callbacks, {JVMTI_EVENT_VM_DEATH})) {
        uninstall();
        return JNI_ERR;
    }
    g_loaded = true;
    tty_agents::log_notice(g_opts.quiet, kTag, "capturing tty → %s%s", g_log_path.c_str(),
                           g_opts.capture_ul ? " (+ UL output)" : "");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
