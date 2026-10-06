/*
 * tty_jfr: JVMTI agent that intercepts JVM diagnostic output from two
 * sources and emits each write as a custom JFR event (me.bechberger.TtyLog).
 *
 * Source 1 — _tty (defaultStream):
 *   Hook: hp::InstanceVtablePatch on the _tty singleton.
 *   Captures: -XX:+PrintCompilation, deopt, thread dumps, etc.
 *
 * Source 2 — LogFileStreamOutput::write (stdout & stderr UL outputs, opt-in):
 *   Enabled with: capture_ul option.
 *   Hook: hp::VtablePatch on LogStdoutOutput / LogStderrOutput vtables.
 *   Captures: -Xlog:gc, -Xlog:compilation, etc. without needing ::tty routing.
 *   Level and tags are read from the LogDecorations struct at verified offsets
 *   (SapMachine 25 aarch64: +0x20 = level, +0x28 = LogTagSet*).
 *
 * All hooks write to a C++-only ring buffer — no JNI, no allocation on the
 * hot path (safe on JIT compiler threads and tty-locked callers).
 * A daemon thread drains the ring every 10 ms and emits TtyLogEvent JFR events.
 *
 * Events visible in JDK Mission Control / `jfr print` under:
 *   Java Virtual Machine → Diagnostics → JVM TTY Write
 *
 * Usage:
 *   java -agentpath:libtty_jfr.dylib \
 *        -XX:StartFlightRecording=filename=out.jfr,dumponexit=true \
 *        -XX:+PrintCompilation MyApp
 *   jfr print --events me.bechberger.TtyLog out.jfr
 *
 * Options (comma-separated, via -agentpath:...=<options>):
 *   verbose              print agent lifecycle messages to stderr
 *   capture_ul           also capture UL output routed to stdout/stderr
 *                        (e.g. -Xlog:gc, -Xlog:compilation — off by default)
 *   skip_original_write  capture without forwarding (silences JVM tty output)
 *   soft_install         continue loading even if a vtable hook fails
 *
 * Startup fails (JNI_ERR) on unknown options.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "agents/common/agent_common.h"
#include "agents/jfr/tty_log_event_bytes.h"

#include <jvmti.h>
#include <jni.h>

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string_view>

// ── Agent identity ─────────────────────────────────────────────────────────────

static constexpr std::string_view kAgent = "tty-jfr";

#define ERR(...) tty_agents::log_error(kAgent, __VA_ARGS__)
#define INFO(v, ...) tty_agents::log_info((v), kAgent, __VA_ARGS__)

// ── Configuration ─────────────────────────────────────────────────────────────

struct Config {
    bool verbose = false;
    bool capture_ul = false;
    bool skip_original_write = false;
    bool soft_install = false;
};

static Config g_config;

// ── Global state ──────────────────────────────────────────────────────────────

static tty_agents::Stats g_stats;
static std::atomic_bool g_uninstalled = false;

// ── LogLevel / LogTag symbol names ────────────────────────────────────────────

HP_MANGLE(log_level_names, "__ZN8LogLevel5_nameE");
HP_MANGLE(log_tag_names, "__ZN6LogTag5_nameE");

// ── Ring buffer ────────────────────────────────────────────────────────────────
// Written by hooks on any thread (no JNI, no alloc).
// Drained by the drain thread (one consumer).

struct LogEntry {
    char level[16];    // e.g. "info"   — empty if unknown
    char area[128];    // e.g. "gc"     — empty if unknown
    char message[512]; // raw write text (truncated on overflow)
};

static constexpr size_t kBufCap = 8192;

static LogEntry g_buf[kBufCap];
static std::atomic<size_t> g_buf_write{0};
static std::atomic<size_t> g_buf_read{0};
static pthread_mutex_t g_buf_lock = PTHREAD_MUTEX_INITIALIZER;

static void push_entry(const LogEntry& e) noexcept {
    pthread_mutex_lock(&g_buf_lock);
    const size_t w = g_buf_write.load(std::memory_order_relaxed);
    const size_t r = g_buf_read.load(std::memory_order_relaxed);
    if (w - r < kBufCap) {
        g_buf[w % kBufCap] = e; // plain struct copy — no heap
        g_buf_write.store(w + 1, std::memory_order_release);
    }
    // Drop silently if full rather than block.
    pthread_mutex_unlock(&g_buf_lock);
}

// ── Utility: safe string copies (no std::string on hot path) ──────────────────

static void copy_field(char* dst, size_t cap, const char* src, size_t n) noexcept {
    if (n >= cap) n = cap - 1;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
}

static void copy_cstr(char* dst, size_t cap, const char* src) noexcept {
    if (!src) {
        dst[0] = '\0';
        return;
    }
    copy_field(dst, cap, src, std::strlen(src));
}

static void trim_right(char* s) noexcept {
    size_t n = std::strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
        s[--n] = '\0';
}

// ── -Xlog text prefix parser ──────────────────────────────────────────────────
// Recognises the format: [<timestamp>][<level>][<tags>] <message>

static bool parse_xlog(const char* str, size_t len, LogEntry& out) noexcept {
    if (!str || len == 0 || str[0] != '[') return false;

    const char* end = str + len;
    struct Field {
        const char* s;
        size_t n;
    };
    Field fields[8];
    int nf = 0;

    const char* scan = str;
    while (scan < end && *scan == '[' && nf < 8) {
        const char* open = scan + 1;
        const char* close =
            static_cast<const char*>(std::memchr(open, ']', static_cast<size_t>(end - open)));
        if (!close) break;
        fields[nf++] = {open, static_cast<size_t>(close - open)};
        scan = close + 1;
    }
    if (nf < 2) return false;

    auto is_level = [](const char* s, size_t n) noexcept {
        return (n == 4 && !std::memcmp(s, "info", 4)) || (n == 5 && !std::memcmp(s, "error", 5)) ||
               (n == 5 && !std::memcmp(s, "debug", 5)) || (n == 5 && !std::memcmp(s, "trace", 5)) ||
               (n == 7 && !std::memcmp(s, "warning", 7));
    };

    int li = -1, ti = -1;
    for (int i = 0; i < nf; i++) {
        if (is_level(fields[i].s, fields[i].n)) {
            li = i;
            if (i + 1 < nf && !is_level(fields[i + 1].s, fields[i + 1].n)) ti = i + 1;
            break;
        }
    }
    if (li < 0) return false;

    copy_field(out.level, sizeof(out.level), fields[li].s, fields[li].n);
    if (ti >= 0) copy_field(out.area, sizeof(out.area), fields[ti].s, fields[ti].n);

    const char* ms = scan;
    while (ms < end && *ms == ' ')
        ++ms;
    const char* me = end;
    while (me > ms && (me[-1] == '\n' || me[-1] == '\r' || me[-1] == ' '))
        --me;
    copy_field(out.message, sizeof(out.message), ms, static_cast<size_t>(me - ms));
    return true;
}

// ── LogDecorations struct access ──────────────────────────────────────────────
// Verified by disassembly on SapMachine 25 aarch64:
//   +0x20 (32): LogLevel::type  (int enum)
//   +0x28 (40): LogTagSet*

enum LogLevelType : int {
    LL_OFF = 0,
    LL_TRACE = 1,
    LL_DEBUG = 2,
    LL_INFO = 3,
    LL_WARNING = 4,
    LL_ERROR = 5,
};

struct LogTagSetView {
    void* _next;
    size_t _ntags;
    uint32_t _tags[5]; // LogTag::type (enum, 32-bit on aarch64)
};

static constexpr uint32_t kMaxTagId = 512; // guard against corrupt data

static const char* const* g_log_level_names = nullptr;
static const char* const* g_log_tag_names = nullptr;

static void tags_from_tagset(void* tagset_ptr, char* dst, size_t cap) noexcept {
    dst[0] = '\0';
    if (!tagset_ptr || !g_log_tag_names) return;
    const LogTagSetView* ts = static_cast<const LogTagSetView*>(tagset_ptr);
    const size_t n = ts->_ntags;
    if (n == 0 || n > 5) return;
    size_t off = 0;
    for (size_t i = 0; i < n; i++) {
        const uint32_t tag_id = ts->_tags[i];
        if (tag_id == 0 || tag_id > kMaxTagId) break;
        const char* name = g_log_tag_names[tag_id];
        if (!name) break;
        const size_t nl = std::strlen(name);
        const size_t need = nl + (off > 0 ? 1 : 0);
        if (off + need >= cap) break;
        if (off > 0) dst[off++] = ',';
        std::memcpy(dst + off, name, nl);
        off += nl;
        dst[off] = '\0';
    }
}

static const char* level_name(int level) noexcept {
    if (!g_log_level_names || level < 0 || level > 5) return "";
    const char* n = g_log_level_names[level];
    return n ? n : "";
}

// ── Xlog hook ─────────────────────────────────────────────────────────────────

using XlogWriteFn = void (*)(void*, const void*, const char*);

static XlogWriteFn g_orig_xlog_stdout = nullptr;
static XlogWriteFn g_orig_xlog_stderr = nullptr;
static hp::VtablePatch<XlogWriteFn> g_patch_stdout;
static hp::VtablePatch<XlogWriteFn> g_patch_stderr;

static void hooked_xlog_write(void* self, const void* decorations, const char* msg,
                              XlogWriteFn orig) noexcept {
    if (orig && !g_config.skip_original_write) orig(self, decorations, msg);
    if (!msg) return;

    g_stats.writes.fetch_add(1, std::memory_order_relaxed);
    g_stats.bytes.fetch_add(std::strlen(msg), std::memory_order_relaxed);

    const auto* dec = static_cast<const uint8_t*>(decorations);
    const int level_val = dec ? *reinterpret_cast<const int*>(dec + 0x20) : 0;
    void* const tagset = dec ? *reinterpret_cast<void* const*>(dec + 0x28) : nullptr;

    LogEntry e{};
    copy_cstr(e.level, sizeof(e.level), level_name(level_val));
    tags_from_tagset(tagset, e.area, sizeof(e.area));
    copy_cstr(e.message, sizeof(e.message), msg);
    trim_right(e.message);
    push_entry(e);
}

static void hooked_xlog_stdout(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stdout);
}
static void hooked_xlog_stderr(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stderr);
}

// ── _tty (defaultStream) hook ─────────────────────────────────────────────────

using TtyWriteFn = void (*)(void*, const char*, size_t);

static TtyWriteFn g_orig_tty_write = nullptr;
static hp::InstanceVtablePatch g_tty_patch;

static void hooked_tty_write(void* self, const char* str, size_t len) noexcept {
    if (g_orig_tty_write && !g_config.skip_original_write) g_orig_tty_write(self, str, len);

    if (!str || len == 0) return;

    g_stats.writes.fetch_add(1, std::memory_order_relaxed);
    g_stats.bytes.fetch_add(len, std::memory_order_relaxed);

    LogEntry e{};
    copy_field(e.message, sizeof(e.message), str, len);
    parse_xlog(str, len, e); // overwrites level/area/message if structured
    push_entry(e);
}

// ── JNI bridge ────────────────────────────────────────────────────────────────

enum JniState : int { UNINIT = 0, READY = 1, FAILED = 2 };

static std::atomic<int> g_jni_state{UNINIT};
static JavaVM* g_jvm = nullptr;
static jclass g_cls = nullptr;
static jmethodID g_emit_mid = nullptr;

static void emit_entry(JNIEnv* env, const LogEntry& e) {
    jstring jlevel = env->NewStringUTF(e.level);
    jstring jarea = env->NewStringUTF(e.area);
    jstring jmsg = env->NewStringUTF(e.message);
    if (jlevel && jarea && jmsg && !env->ExceptionCheck())
        env->CallStaticVoidMethod(g_cls, g_emit_mid, jlevel, jarea, jmsg);
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (jlevel) env->DeleteLocalRef(jlevel);
    if (jarea) env->DeleteLocalRef(jarea);
    if (jmsg) env->DeleteLocalRef(jmsg);
}

static size_t drain_buffer(JNIEnv* env) {
    if (g_jni_state.load(std::memory_order_acquire) != READY) return 0;
    size_t drained = 0;
    for (;;) {
        const size_t r = g_buf_read.load(std::memory_order_acquire);
        const size_t w = g_buf_write.load(std::memory_order_acquire);
        if (r == w) break;
        emit_entry(env, g_buf[r % kBufCap]);
        g_buf_read.store(r + 1, std::memory_order_release);
        ++drained;
    }
    return drained;
}

// ── Drain thread ──────────────────────────────────────────────────────────────

static pthread_t g_drain_tid = 0;
static std::atomic_bool g_drain_stop = false;

static void* drain_thread_fn(void*) {
    JNIEnv* env = nullptr;
    JavaVMAttachArgs args{JNI_VERSION_1_8, (char*)"tty-jfr-drain", nullptr};
    if (g_jvm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env), &args) != JNI_OK ||
        !env) {
        ERR("drain thread failed to attach");
        return nullptr;
    }
    INFO(g_config.verbose, "drain thread started");

    while (!g_drain_stop.load(std::memory_order_acquire)) {
        drain_buffer(env);
        constexpr struct timespec kSleep{0, 10 * 1000 * 1000}; // 10 ms
        nanosleep(&kSleep, nullptr);
    }
    drain_buffer(env);
    g_jvm->DetachCurrentThread();
    return nullptr;
}

static void start_drain_thread() {
    g_drain_stop.store(false, std::memory_order_relaxed);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
    if (pthread_create(&g_drain_tid, &attr, drain_thread_fn, nullptr) != 0) {
        ERR("failed to create drain thread");
        g_drain_tid = 0;
    }
    pthread_attr_destroy(&attr);
}

static void stop_drain_thread() {
    if (!g_drain_tid) return;
    g_drain_stop.store(true, std::memory_order_release);
    pthread_join(g_drain_tid, nullptr);
    g_drain_tid = 0;
}

// ── JNI init (once, from VMInit) ─────────────────────────────────────────────

static bool init_jni(JNIEnv* env) {
    // Define TtyLogEvent on the bootstrap classloader using the embedded bytes.
    const auto* klass_bytes = reinterpret_cast<const jbyte*>(kTtyLogEventClass);
    jclass def = env->DefineClass("TtyLogEvent", nullptr, klass_bytes, kTtyLogEventClassLen);
    if (def) {
        env->DeleteLocalRef(def);
    } else if (env->ExceptionCheck()) {
        // Already defined (e.g. double-loaded agent) — clear and continue to FindClass.
        env->ExceptionClear();
    }

    jclass cls = env->FindClass("TtyLogEvent");
    if (!cls || env->ExceptionCheck()) {
        env->ExceptionClear();
        ERR("TtyLogEvent class not found after DefineClass");
        return false;
    }
    jclass ref = static_cast<jclass>(env->NewGlobalRef(cls));
    env->DeleteLocalRef(cls);
    if (!ref) return false;

    jmethodID mid = env->GetStaticMethodID(
        ref, "emit", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!mid || env->ExceptionCheck()) {
        env->ExceptionClear();
        ERR("TtyLogEvent.emit method not found");
        env->DeleteGlobalRef(ref);
        return false;
    }

    g_cls = ref;
    g_emit_mid = mid;
    g_jni_state.store(READY, std::memory_order_release);
    INFO(g_config.verbose, "JNI bridge ready");
    return true;
}

// ── Install / uninstall ───────────────────────────────────────────────────────

static bool g_installed = false;

// Hook _tty only — safe to call before VMInit.
static void install_tty() {
    if (g_tty_patch.is_active()) return;

    void* tty_sym = hp::find_symbol("libjvm", hp::syms::tty);
    if (!tty_sym) return;
    void* stream = *static_cast<void**>(tty_sym);
    if (!stream) return;

    void** vtable = *static_cast<void***>(stream);
    const int slot =
        hp::find_vtable_slot(HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));
    auto** cls_vtab = static_cast<void**>(
        hp::find_symbol("libjvm", hp::make_vtable_sym("defaultStream").c_str()));
    if (slot < 0 || !cls_vtab || vtable[slot] != cls_vtab[2 + slot]) return;

    if (g_tty_patch.prepare(stream,
                            HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long))) {
        g_orig_tty_write = reinterpret_cast<TtyWriteFn>(vtable[slot]);
        g_tty_patch.patch_slot(slot, reinterpret_cast<void*>(hooked_tty_write));
        g_tty_patch.commit(stream);
        INFO(g_config.verbose, "_tty hook installed (slot %d)", slot);
    }
}

static bool install() {
    if (g_installed) return true;

    bool any_hook = false;

    // Hook 1: _tty (defaultStream) ─────────────────────────────────────────────
    if (g_tty_patch.is_active()) {
        any_hook = true; // already installed by install_tty()
    } else {
        void* tty_sym = hp::find_symbol("libjvm", hp::syms::tty);
        if (tty_sym) {
            void* stream = *static_cast<void**>(tty_sym);
            if (stream) {
                void** vtable = *static_cast<void***>(stream);
                const int slot = hp::find_vtable_slot(
                    HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));
                auto** cls_vtab = static_cast<void**>(
                    hp::find_symbol("libjvm", hp::make_vtable_sym("defaultStream").c_str()));
                const bool free = slot >= 0 && cls_vtab && vtable[slot] == cls_vtab[2 + slot];

                if (slot >= 0 && !free)
                    ERR("defaultStream::write already redirected — not chaining");

                if (free && g_tty_patch.prepare(stream, HP_SLOT_ARGS(defaultStream, write,
                                                                     char const*, unsigned long))) {
                    g_orig_tty_write = reinterpret_cast<TtyWriteFn>(vtable[slot]);
                    g_tty_patch.patch_slot(slot, reinterpret_cast<void*>(hooked_tty_write));
                    g_tty_patch.commit(stream);
                    INFO(g_config.verbose, "_tty hook installed (slot %d)", slot);
                    any_hook = true;
                }
            }
        } else {
            ERR("_tty not found in libjvm");
        }
    }

    // Hook 2: LogStdoutOutput::write ────────────────────────────────────────────
    if (g_config.capture_ul &&
        g_patch_stdout._init(
            HP_SLOT_INHERITED_ARGS(LogStdoutOutput, LogFileStreamOutput, write, LogDecorations),
            hooked_xlog_stdout)) {
        g_orig_xlog_stdout = g_patch_stdout.orig;
        INFO(g_config.verbose, "LogStdoutOutput::write hooked");
        any_hook = true;
    }

    // Hook 3: LogStderrOutput::write ────────────────────────────────────────────
    if (g_config.capture_ul &&
        g_patch_stderr._init(
            HP_SLOT_INHERITED_ARGS(LogStderrOutput, LogFileStreamOutput, write, LogDecorations),
            hooked_xlog_stderr)) {
        g_orig_xlog_stderr = g_patch_stderr.orig;
        INFO(g_config.verbose, "LogStderrOutput::write hooked");
        any_hook = true;
    }

    if (any_hook) g_installed = true;
    return any_hook;
}

static void uninstall() {
    if (g_uninstalled.exchange(true)) return;

    if (g_tty_patch.is_active()) {
        g_tty_patch.shutdown();
        g_orig_tty_write = nullptr;
    }
    g_patch_stdout.revert();
    g_patch_stderr.revert();
    g_orig_xlog_stdout = g_orig_xlog_stderr = nullptr;

    if (g_cls) {
        JNIEnv* env = nullptr;
        if (g_jvm && g_jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_8) == JNI_OK &&
            env)
            env->DeleteGlobalRef(g_cls);
        g_cls = nullptr;
    }

    INFO(g_config.verbose, "uninstalled  captured=%llu writes / %llu bytes",
         static_cast<unsigned long long>(g_stats.writes.load()),
         static_cast<unsigned long long>(g_stats.bytes.load()));
}

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    if (init_jni(env)) {
        const bool ok = install();
        if (!ok && !g_config.soft_install)
            ERR("no hooks installed — JFR events will not be emitted");
        const size_t flushed = drain_buffer(env);
        INFO(g_config.verbose, "flushed %zu pre-init buffered writes", flushed);
        start_drain_thread();
    } else {
        ERR("JNI init failed — JFR events will not be emitted; hooks still installed");
        install();
    }
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv* env) {
    stop_drain_thread();
    if (env && g_jni_state.load(std::memory_order_acquire) == READY) drain_buffer(env);
    uninstall();
}

// ── Option parser ─────────────────────────────────────────────────────────────

static bool parse_options(const char* options) {
    if (!options || *options == '\0') return true;

    std::string_view input{options};

    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto option = input.substr(0, comma);

        if (option == "verbose") {
            g_config.verbose = true;
        } else if (option == "quiet") {
            // no-op: default is already non-verbose; accepted for compatibility
        } else if (option == "capture_ul") {
            g_config.capture_ul = true;
        } else if (option == "skip_original_write") {
            g_config.skip_original_write = true;
        } else if (option == "soft_install") {
            g_config.soft_install = true;
        } else if (!option.empty()) {
            ERR("unknown option '%.*s'", static_cast<int>(option.size()), option.data());
            return false;
        }

        if (comma == std::string_view::npos) break;
        input.remove_prefix(comma + 1);
    }
    return true;
}

// ── Agent entry ───────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {

    if (!parse_options(options)) return JNI_ERR;

    hp::g_log_level = g_config.verbose ? 1 : 0;

    g_jvm = vm;

    // Resolve LogLevel::_name[] and LogTag::_name[] for structured extraction.
    g_log_level_names = static_cast<const char* const*>(hp::find_symbol("libjvm", log_level_names));
    g_log_tag_names = static_cast<const char* const*>(hp::find_symbol("libjvm", log_tag_names));

    if (!g_log_level_names)
        INFO(g_config.verbose, "LogLevel::_name not found — level field will be empty");
    if (!g_log_tag_names)
        INFO(g_config.verbose, "LogTag::_name not found — area field will be empty");

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_1_2) != JNI_OK) {
        ERR("GetEnv failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;

    if (!hp::setup_events(jvmti, "tty-jfr", cbs, {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    // Hook _tty early so pre-VMInit output (e.g. -XX:+PrintCompilation) is
    // buffered and skip_original_write takes effect from the start.
    {
        void* sym = hp::find_symbol("libjvm", hp::syms::tty);
        if (sym && *static_cast<void**>(sym)) install_tty();
    }

    INFO(g_config.verbose, "loaded — buffering writes until VMInit");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
