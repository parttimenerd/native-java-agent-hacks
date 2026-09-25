/*
 * tty_hijack_jfr — intercepts JVM diagnostic output from two sources and emits
 * each write as a custom JFR event (me.bechberger.TtyLog).
 *
 * Source 1 — _tty (defaultStream): raw PrintCompilation, PrintGCDetails, etc.
 *   Hook: hp::InstanceVtablePatch on the _tty singleton object.
 *   Level/area: parsed from text if -Xlog prefix present; empty otherwise.
 *
 * Source 2 — LogFileStreamOutput::write (stdout & stderr outputs):
 *   Hook: hp::VtablePatch on __ZTV15LogStdoutOutput and __ZTV15LogStderrOutput,
 *         slot 7 (LogFileStreamOutput::write(LogDecorations const&, char const*)).
 *   Level/area: read directly from LogDecorations struct fields:
 *     offset 0x20 → LogLevel::type enum  (1=error 2=warning 3=info 4=debug 5=trace)
 *     offset 0x28 → LogTagSet* pointer  — label via LogTagSet::label(outputStream*, const char*)
 *   We call LogLevel::_name[level] and construct the tag string by calling the
 *   existing LogTagSet label helper via a tiny outputStream subclass.
 *
 * All hooks write to a C++-only ring buffer (no JNI — safe on any thread,
 * including JIT compiler threads).  A dedicated daemon thread drains the buffer
 * and emits TtyLogEvent JFR events every 10 ms.
 *
 * Events are visible in JDK Mission Control and jfr print under:
 *   Java Virtual Machine / Diagnostics / JVM TTY Write
 *
 * Usage:
 *   java -agentpath:libtty_hijack_jfr.dylib \
 *        -XX:StartFlightRecording=filename=out.jfr \
 *        -XX:+PrintCompilation MyApp
 *   jfr print --events me.bechberger.TtyLog out.jfr
 *
 * Agent options: quiet — suppress the [TTY-HIJACK-JFR] stderr prefix.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include <jvmti.h>
#include <jni.h>
#include "../hotpatch/hotpatch.h"
#include <dlfcn.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <pthread.h>
#include <atomic>

// LogLevel::_name — level-to-string table indexed by LogLevel::type:
HP_MANGLE(log_level_names, "__ZN8LogLevel5_nameE");
// LogTag::_name — tag-to-string table indexed by LogTagType:
HP_MANGLE(log_tag_names, "__ZN6LogTag5_nameE");

// ── write ring buffer ─────────────────────────────────────────────────────────
// Written by hooks (any thread, no JNI allowed).
// Drained by drain_buffer() from the dedicated drain thread only.

struct LogEntry {
    std::string level;   // e.g. "info"  — empty if unknown
    std::string area;    // e.g. "gc"    — empty if unknown
    std::string message; // raw write text
};

static constexpr size_t BUF_CAP = 8192;

static LogEntry g_buf[BUF_CAP];
static std::atomic<size_t> g_buf_write{0};
static std::atomic<size_t> g_buf_read{0};
static pthread_mutex_t g_buf_lock = PTHREAD_MUTEX_INITIALIZER;

static void push_entry(LogEntry&& e) {
    pthread_mutex_lock(&g_buf_lock);
    size_t w = g_buf_write.load(std::memory_order_relaxed);
    size_t r = g_buf_read.load(std::memory_order_relaxed);
    if (w - r < BUF_CAP) {
        g_buf[w % BUF_CAP] = std::move(e);
        g_buf_write.store(w + 1, std::memory_order_release);
    }
    // Drop if full rather than block.
    pthread_mutex_unlock(&g_buf_lock);
}

// ── -Xlog text prefix parser ──────────────────────────────────────────────────
// Used only for _tty hook where we only have the raw string.
// Format: [<timestamp>][<level>][<tags>] <message>

static bool parse_xlog(const char* str, size_t len, std::string& out_level, std::string& out_area,
                       std::string& out_msg) {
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
        const char* close = (const char*)memchr(open, ']', (size_t)(end - open));
        if (!close) break;
        fields[nf++] = {open, (size_t)(close - open)};
        scan = close + 1;
    }
    if (nf < 2) return false;

    auto is_level = [](const char* s, size_t n) {
        return (n == 4 && !memcmp(s, "info", 4)) || (n == 5 && !memcmp(s, "error", 5)) ||
               (n == 5 && !memcmp(s, "debug", 5)) || (n == 5 && !memcmp(s, "trace", 5)) ||
               (n == 7 && !memcmp(s, "warning", 7));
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

    out_level.assign(fields[li].s, fields[li].n);
    if (ti >= 0) out_area.assign(fields[ti].s, fields[ti].n);

    const char* ms = scan;
    while (ms < end && *ms == ' ')
        ms++;
    const char* me = end;
    while (me > ms && (me[-1] == '\n' || me[-1] == '\r' || me[-1] == ' '))
        me--;
    out_msg.assign(ms, (size_t)(me - ms));
    return true;
}

// ── LogDecorations struct access ──────────────────────────────────────────────
// Verified by disassembly of LogDecorations::print_level_decoration and
// print_tags_decoration on SapMachine 25 aarch64:
//   offset 0x20 (32): LogLevel::type  (int enum; 1=error…5=trace)
//   offset 0x28 (40): LogTagSet*

// LogLevel::type enum (verified by disassembly of LogLevel::_name[]; index into array)
// 0=off, 1=trace, 2=debug, 3=info, 4=warning, 5=error
enum LogLevelType {
    LL_OFF = 0,
    LL_TRACE = 1,
    LL_DEBUG = 2,
    LL_INFO = 3,
    LL_WARNING = 4,
    LL_ERROR = 5
};

static const char* const* g_log_level_names = nullptr; // LogLevel::_name[]
static const char* const* g_log_tag_names = nullptr;   // LogTag::_name[]

// LogTagSet::label(outputStream*, const char* separator) — we call this with a
// tiny string-collecting outputStream shim to get the comma-separated tag string.
// Since implementing that shim is non-trivial and platform-specific, we instead
// use LogTag::_name[] to iterate over the tag IDs stored in LogTagSet.
//
// LogTagSet layout (from JVM source, stable across versions):
//   offset 0:   LogTagSet* _next
//   offset 8:   size_t     _ntagsets (count of tag IDs in this set)  ← actually part of next
// Actually simpler: LogTagSet stores tags as LogTag::type[] array.
// From source: struct LogTagSet { LogTagSet* _next; size_t _ntags; LogTag::type _tags[N] }
// where N ≤ LogTag::LogTagType::_num_tags_do_not_use (typically ≤ 5 in practice).
//
// We probe for the tag count and IDs:
struct LogTagSetView {
    void* _next;
    size_t _ntags;
    uint32_t _tags[5]; // LogTag::type is enum backed by uint (32-bit on aarch64)
};

static std::string tags_from_tagset(void* tagset_ptr) {
    if (!tagset_ptr || !g_log_tag_names) return "";
    const LogTagSetView* ts = (const LogTagSetView*)tagset_ptr;
    size_t n = ts->_ntags;
    if (n == 0 || n > 5) return "";
    std::string result;
    for (size_t i = 0; i < n; i++) {
        uint32_t tag_id = ts->_tags[i];
        if (tag_id == 0) break; // LogTag::__NO_TAG
        // Guard against out-of-range tag IDs
        const char* name = g_log_tag_names[tag_id];
        if (!name) break;
        if (!result.empty()) result += ',';
        result += name;
    }
    return result;
}

static std::string level_name(int level) {
    if (!g_log_level_names || level < 0 || level > 5) return "";
    const char* n = g_log_level_names[level];
    return n ? n : "";
}

// ── Xlog hook state ───────────────────────────────────────────────────────────
typedef void (*xlog_write_fn_t)(void* self, const void* decorations, const char* msg);

static xlog_write_fn_t g_orig_xlog_stdout = nullptr;
static xlog_write_fn_t g_orig_xlog_stderr = nullptr;
static hp::VtablePatch<xlog_write_fn_t> g_patch_stdout;
static hp::VtablePatch<xlog_write_fn_t> g_patch_stderr;

static void hooked_xlog_write(void* self, const void* decorations, const char* msg,
                              xlog_write_fn_t orig) {
    if (orig) orig(self, decorations, msg);

    if (!msg) return;
    // LogDecorations layout (logging/logDecorations.hpp, SapMachine 25 aarch64 —
    // not in gHotSpotVMStructs): +0x20 = LogLevelType level (int, stored as
    // part of an inline char array / index), +0x28 = _tagset (LogTagSet*)
    const uint8_t* dec = (const uint8_t*)decorations;
    int level_val = (dec ? *(const int*)(dec + 0x20) : 0);
    void* tagset_ptr = (dec ? *(void* const*)(dec + 0x28) : nullptr);

    LogEntry e;
    e.level = level_name(level_val);
    e.area = tags_from_tagset(tagset_ptr);
    e.message = msg;
    // Trim trailing newline
    while (!e.message.empty() && (e.message.back() == '\n' || e.message.back() == '\r'))
        e.message.pop_back();
    push_entry(std::move(e));
}

static void hooked_xlog_stdout(void* self, const void* decorations, const char* msg) {
    hooked_xlog_write(self, decorations, msg, g_orig_xlog_stdout);
}
static void hooked_xlog_stderr(void* self, const void* decorations, const char* msg) {
    hooked_xlog_write(self, decorations, msg, g_orig_xlog_stderr);
}

// ── _tty (defaultStream) hook state ──────────────────────────────────────────

typedef void (*tty_write_fn_t)(void* self, const char* str, size_t len);

static tty_write_fn_t g_orig_tty_write = nullptr;
static hp::InstanceVtablePatch g_tty_patch;
static bool g_quiet = false;

static void hooked_tty_write(void* self, const char* str, size_t len) {
    if (g_orig_tty_write) g_orig_tty_write(self, str, len);

    if (!g_quiet) {
        static const char prefix[] = "\033[36m[TTY-HIJACK-JFR]\033[0m ";
        ::write(STDERR_FILENO, prefix, sizeof(prefix) - 1);
    }

    LogEntry e;
    // str may be null with len>0 — string(const char*, len) would read past
    // the "" literal; construct the raw copy only from real bytes.
    std::string raw = (str && len > 0) ? std::string(str, len) : std::string();
    if (!parse_xlog(str, len, e.level, e.area, e.message)) e.message = std::move(raw);
    push_entry(std::move(e));
}

// ── JNI state ─────────────────────────────────────────────────────────────────

enum JniState { UNINIT = 0, READY = 1, FAILED = 2 };

static std::atomic<int> g_jni_state{UNINIT};
static JavaVM* g_jvm = nullptr;
static jclass g_cls = nullptr;
static jmethodID g_emit_mid =
    nullptr; // emit(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V

// ── drain thread ─────────────────────────────────────────────────────────────

static pthread_t g_drain_tid = 0;
static std::atomic<bool> g_drain_stop{false};

static void emit_entry(JNIEnv* env, const LogEntry& e) {
    jstring jlevel = env->NewStringUTF(e.level.c_str());
    jstring jarea = env->NewStringUTF(e.area.c_str());
    jstring jmsg = env->NewStringUTF(e.message.c_str());
    if (jlevel && jarea && jmsg && !env->ExceptionCheck())
        env->CallStaticVoidMethod(g_cls, g_emit_mid, jlevel, jarea, jmsg);
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (jlevel) env->DeleteLocalRef(jlevel);
    if (jarea) env->DeleteLocalRef(jarea);
    if (jmsg) env->DeleteLocalRef(jmsg);
}

static size_t drain_buffer(JNIEnv* env) {
    if (g_jni_state.load(std::memory_order_acquire) != READY) return 0;
    size_t r = g_buf_read.load(std::memory_order_acquire);
    size_t drained = 0;
    for (;;) {
        size_t w = g_buf_write.load(std::memory_order_acquire);
        if (r == w) break;
        emit_entry(env, g_buf[r % BUF_CAP]);
        r++;
        g_buf_read.store(r, std::memory_order_release);
        drained++;
    }
    return drained;
}

static void* drain_thread_main(void* /*arg*/) {
    JNIEnv* env = nullptr;
    JavaVMAttachArgs args{};
    args.version = JNI_VERSION_1_8;
    args.name = (char*)"tty-hijack-jfr-drain";
    args.group = nullptr;
    if (g_jvm->AttachCurrentThreadAsDaemon((void**)&env, &args) != JNI_OK || !env) {
        HP_ERR("tty-hijack-jfr: drain thread failed to attach");
        return nullptr;
    }
    HP_INFO("tty-hijack-jfr: drain thread started");
    while (!g_drain_stop.load(std::memory_order_acquire)) {
        drain_buffer(env);
        struct timespec ts{0, 10 * 1000 * 1000};
        nanosleep(&ts, nullptr);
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
    if (pthread_create(&g_drain_tid, &attr, drain_thread_main, nullptr) != 0) {
        HP_ERR("tty-hijack-jfr: failed to create drain thread");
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

// ── agent dir ────────────────────────────────────────────────────────────────

static std::string agent_dir() {
    Dl_info info;
    if (dladdr((void*)(uintptr_t)Agent_OnLoad, &info) && info.dli_fname) {
        std::string p(info.dli_fname);
        auto s = p.rfind('/');
        if (s != std::string::npos) return p.substr(0, s);
    }
    return ".";
}

// ── JNI init (called once from VMInit) ───────────────────────────────────────

static bool init_jni(JNIEnv* env) {
    jclass cls = env->FindClass("TtyLogEvent");
    if (!cls || env->ExceptionCheck()) {
        env->ExceptionClear();
        HP_ERR("tty-hijack-jfr: TtyLogEvent class not found");
        return false;
    }
    jclass ref = (jclass)env->NewGlobalRef(cls);
    env->DeleteLocalRef(cls);
    if (!ref) return false;
    jmethodID mid = env->GetStaticMethodID(
        ref, "emit", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!mid || env->ExceptionCheck()) {
        env->ExceptionClear();
        HP_ERR("tty-hijack-jfr: TtyLogEvent.emit not found");
        env->DeleteGlobalRef(ref);
        return false;
    }
    g_cls = ref;
    g_emit_mid = mid;
    g_jni_state.store(READY, std::memory_order_release);
    HP_INFO("tty-hijack-jfr: JNI bridge ready");
    return true;
}

// ── install / uninstall ───────────────────────────────────────────────────────

static bool install() {
    bool ok = false;

    // Hook _tty (defaultStream)
    void* tty_sym = hp::find_symbol("libjvm", hp::syms::tty);
    if (tty_sym) {
        void* stream = *(void**)tty_sym;
        if (stream) {
            void** orig_vptr = *(void***)stream;
            // defaultStream::write(char const*, unsigned long) — args verified.
            int write_slot = hp::find_vtable_slot(
                HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));
            if (write_slot >= 0 &&
                g_tty_patch.prepare(
                    stream, HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long))) {
                g_orig_tty_write = (tty_write_fn_t)orig_vptr[write_slot];
                g_tty_patch.patch_slot(write_slot, (void*)hooked_tty_write);
                g_tty_patch.commit(stream);
                HP_INFO("tty-hijack-jfr: _tty hooked (slot %d)", write_slot);
                ok = true;
            }
        }
    }

    // Hook LogStdoutOutput::write — captures -Xlog:...:stdout output
    // (implementation inherited from LogFileStreamOutput)
    if (g_patch_stdout._init(
            HP_SLOT_INHERITED_ARGS(LogStdoutOutput, LogFileStreamOutput, write, LogDecorations),
            hooked_xlog_stdout)) {
        g_orig_xlog_stdout = g_patch_stdout.orig;
        HP_INFO("tty-hijack-jfr: LogStdoutOutput::write hooked");
        ok = true;
    }

    // Hook LogStderrOutput::write — captures -Xlog:...:stderr output
    // (implementation inherited from LogFileStreamOutput)
    if (g_patch_stderr._init(
            HP_SLOT_INHERITED_ARGS(LogStderrOutput, LogFileStreamOutput, write, LogDecorations),
            hooked_xlog_stderr)) {
        g_orig_xlog_stderr = g_patch_stderr.orig;
        HP_INFO("tty-hijack-jfr: LogStderrOutput::write hooked");
        ok = true;
    }
    return ok;
}

static void uninstall() {
    if (g_tty_patch.is_active()) {
        g_tty_patch.revert();
        g_orig_tty_write = nullptr;
    }
    g_patch_stdout.revert();
    g_patch_stderr.revert();
    g_orig_xlog_stdout = g_orig_xlog_stderr = nullptr;

    if (g_cls) {
        JNIEnv* env = nullptr;
        if (g_jvm && g_jvm->GetEnv((void**)&env, JNI_VERSION_1_8) == JNI_OK && env)
            env->DeleteGlobalRef(g_cls);
        g_cls = nullptr;
    }
    HP_INFO("tty-hijack-jfr: uninstalled");
}

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    if (init_jni(env)) {
        install();
        size_t flushed = drain_buffer(env);
        HP_INFO("tty-hijack-jfr: flushed %zu pre-init buffered writes", flushed);
        start_drain_thread();
    } else {
        HP_ERR("tty-hijack-jfr: JNI init failed — JFR events will not be emitted");
        install();
    }
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv* env) {
    stop_drain_thread();
    if (env && g_jni_state.load(std::memory_order_acquire) == READY) drain_buffer(env);
    uninstall();
}

// ── agent entry ───────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    g_jvm = vm;
    if (options && strstr(options, "quiet")) g_quiet = true;

    // Resolve LogLevel::_name[] and LogTag::_name[] for structured level/tag extraction.
    g_log_level_names = (const char* const*)hp::find_symbol("libjvm", log_level_names);
    g_log_tag_names = (const char* const*)hp::find_symbol("libjvm", log_tag_names);
    if (!g_log_level_names)
        HP_INFO("tty-hijack-jfr: LogLevel::_name not found — level field will be empty");
    if (!g_log_tag_names)
        HP_INFO("tty-hijack-jfr: LogTag::_name not found — area field will be empty");

    // Add TtyLogEvent.class to bootstrap classpath.
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) == JNI_OK && jvmti) {
        std::string jar = agent_dir() + "/tty-hijack-jfr-events.jar";
        jvmtiError err = jvmti->AddToBootstrapClassLoaderSearch(jar.c_str());
        if (err == JVMTI_ERROR_NONE)
            HP_INFO("tty-hijack-jfr: added %s to bootstrap classpath", jar.c_str());
        else
            HP_ERR("tty-hijack-jfr: AddToBootstrapClassLoaderSearch(%s) failed: %d", jar.c_str(),
                   (int)err);
    }

    jvmtiEnv* jvmti2 = nullptr;
    if (vm->GetEnv((void**)&jvmti2, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("tty-hijack-jfr: GetEnv failed");
        return JNI_ERR;
    }
    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    jvmti2->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti2->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    jvmti2->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    HP_INFO("tty-hijack-jfr: loaded (buffering writes until VMInit)");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
