/*
 * structured-jvm-log-bridge — intercept JVM diagnostic writes flowing through
 * the global `tty` defaultStream object, parse simple `-Xlog` decorations when
 * present, and bridge structured records to Java.
 *
 * Data flow:
 *   defaultStream::write (any JVM thread, possibly holding the tty lock)
 *     -> hooked_write: copy into a fixed-size ring buffer, call the original
 *   drain thread (attached daemon, every 10 ms)
 *     -> Demo.recordLog(level, area, message) via JNI
 *
 * Scope is observation-only: the original write always runs. Only the drain
 * thread touches JNI, so the hot-path hook makes no re-entrant JVM calls.
 * The hook is an hp::InstanceVtablePatch on the `tty` object only (installed at
 * VMInit, reverted on VMDeath / Agent_OnUnload). A class named `Demo` gets the
 * counter natives and must declare static recordLog(String,String,String).
 */

#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <atomic>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

using write_fn_t = void (*)(void* self, const char* str, size_t len);

// defaultStream::write(const char*, size_t) — the virtual every tty print funnels into.
static const hp::SlotSpec kDefaultStreamWrite =
    HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long);

// hooked_write runs from within defaultStream::write — while the caller may
// hold the tty lock (JVM-internal). AGENTS.md rule 8: no heap allocation on
// that path, so fields are fixed-size POD buffers (truncate-on-overflow),
// the tty-hijack pre-allocation pattern.
struct LogEntry {
    char level[32];
    char area[32];
    char message[512];
};

static void copy_field(char* dst, size_t cap, const char* src, size_t n) {
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static constexpr size_t kBufferCapacity = 2048;

static JavaVM* g_vm = nullptr;
static jvmtiEnv* g_jvmti = nullptr;
static hp::InstanceVtablePatch g_patch;
static write_fn_t g_orig_write = nullptr;
static std::atomic<bool> g_stop_drain{false};
static pthread_t g_drain_thread = 0;
static pthread_mutex_t g_buffer_lock = PTHREAD_MUTEX_INITIALIZER;
static LogEntry g_buffer[kBufferCapacity];
static std::atomic<size_t> g_read_index{0};
static std::atomic<size_t> g_write_index{0};
static std::atomic<uint64_t> g_seen{0};
static std::atomic<uint64_t> g_dropped{0};
static std::atomic<uint64_t> g_emitted{0};
static std::atomic<uint64_t> g_structured{0};
static std::atomic<uint64_t> g_unstructured{0};

static jclass g_demo_class = nullptr;
static jmethodID g_emit_method = nullptr;

static bool parse_xlog(const char* str, size_t len, LogEntry& out) {
    if (!str || len == 0 || str[0] != '[') return false;

    const char* p = str;
    const char* end = str + len;

    const char* fields[3]; // (begin, len) pairs — no allocation
    size_t lens[3];
    int found = 0;
    while (p < end && *p == '[' && found < 3) {
        const char* close = (const char*)memchr(p, ']', (size_t)(end - p));
        if (!close) return false;
        fields[found] = p + 1;
        lens[found] = (size_t)(close - (p + 1));
        found++;
        p = close + 1;
    }
    if (found < 3) return false;
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;

    copy_field(out.level, sizeof(out.level), fields[1], lens[1]);
    copy_field(out.area, sizeof(out.area), fields[2], lens[2]);
    copy_field(out.message, sizeof(out.message), p, (size_t)(end - p));
    return out.level[0] || out.area[0] || out.message[0];
}

static void push_entry(const LogEntry& entry) {
    pthread_mutex_lock(&g_buffer_lock);
    size_t w = g_write_index.load(std::memory_order_relaxed);
    size_t r = g_read_index.load(std::memory_order_relaxed);
    if (w - r < kBufferCapacity) {
        g_buffer[w % kBufferCapacity] = entry;
        g_write_index.store(w + 1, std::memory_order_release);
    } else {
        g_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    pthread_mutex_unlock(&g_buffer_lock);
}

static void hooked_write(void* self, const char* str, size_t len) {
    g_seen.fetch_add(1, std::memory_order_relaxed);

    LogEntry entry{}; // POD — zero-init keeps level/area valid on the fallback path
    if (parse_xlog(str, len, entry)) {
        g_structured.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_unstructured.fetch_add(1, std::memory_order_relaxed);
        if (str && len > 0) copy_field(entry.message, sizeof(entry.message), str, len);
    }
    push_entry(entry); // plain struct copy under lock; no heap traffic
    g_orig_write(self, str, len);
}

static jlong JNICALL n_seen(JNIEnv*, jclass) {
    return (jlong)g_seen.load(std::memory_order_relaxed);
}
static jlong JNICALL n_dropped(JNIEnv*, jclass) {
    return (jlong)g_dropped.load(std::memory_order_relaxed);
}
static jlong JNICALL n_emitted(JNIEnv*, jclass) {
    return (jlong)g_emitted.load(std::memory_order_relaxed);
}
static jlong JNICALL n_structured(JNIEnv*, jclass) {
    return (jlong)g_structured.load(std::memory_order_relaxed);
}
static jlong JNICALL n_unstructured(JNIEnv*, jclass) {
    return (jlong)g_unstructured.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("seenCount"), const_cast<char*>("()J"), (void*)n_seen},
    {const_cast<char*>("droppedCount"), const_cast<char*>("()J"), (void*)n_dropped},
    {const_cast<char*>("emittedCount"), const_cast<char*>("()J"), (void*)n_emitted},
    {const_cast<char*>("structuredCount"), const_cast<char*>("()J"), (void*)n_structured},
    {const_cast<char*>("unstructuredCount"), const_cast<char*>("()J"), (void*)n_unstructured},
};

static size_t drain_buffer(JNIEnv* env) {
    if (!g_demo_class || !g_emit_method) return 0;
    size_t drained = 0;
    size_t r = g_read_index.load(std::memory_order_acquire);
    for (;;) {
        size_t w = g_write_index.load(std::memory_order_acquire);
        if (r == w) break;
        LogEntry& e = g_buffer[r % kBufferCapacity];
        jstring level = env->NewStringUTF(e.level);
        jstring area = env->NewStringUTF(e.area);
        jstring message = env->NewStringUTF(e.message);
        if (level && area && message && !env->ExceptionCheck()) {
            env->CallStaticVoidMethod(g_demo_class, g_emit_method, level, area, message);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (level) env->DeleteLocalRef(level);
        if (area) env->DeleteLocalRef(area);
        if (message) env->DeleteLocalRef(message);
        r++;
        g_read_index.store(r, std::memory_order_release);
        g_emitted.fetch_add(1, std::memory_order_relaxed);
        drained++;
    }
    return drained;
}

static void* drain_main(void*) {
    JNIEnv* env = nullptr;
    JavaVMAttachArgs args{};
    args.version = JNI_VERSION_1_8;
    args.name = (char*)"structured-jvm-log-bridge-drain";
    if (g_vm->AttachCurrentThreadAsDaemon((void**)&env, &args) != JNI_OK || !env) {
        HP_ERR("structured-jvm-log-bridge: drain thread attach failed");
        return nullptr;
    }
    while (!g_stop_drain.load(std::memory_order_acquire)) {
        drain_buffer(env);
        struct timespec ts{0, 10 * 1000 * 1000};
        nanosleep(&ts, nullptr);
    }
    drain_buffer(env);
    g_vm->DetachCurrentThread();
    return nullptr;
}

static bool install_patch() {
    void* tty_sym = hp::find_symbol("libjvm", hp::syms::tty);
    if (!tty_sym) {
        HP_ERR("structured-jvm-log-bridge: _tty symbol not found");
        return false;
    }
    void* stream = *(void**)tty_sym;
    if (!stream) {
        HP_ERR("structured-jvm-log-bridge: _tty stream is null");
        return false;
    }
    int slot = hp::find_vtable_slot(kDefaultStreamWrite);
    if (slot < 0) {
        HP_ERR("structured-jvm-log-bridge: failed to resolve defaultStream::write slot");
        return false;
    }
    if (!g_patch.prepare(stream, kDefaultStreamWrite)) return false;
    // g_orig_write must be valid before commit() makes the hook reachable.
    g_orig_write = (write_fn_t)g_patch.saved_slot(slot);
    if (!g_orig_write || !g_patch.patch_slot(slot, (void*)hooked_write)) {
        HP_ERR("structured-jvm-log-bridge: failed to patch defaultStream::write slot %d", slot);
        return false;
    }
    g_patch.commit(stream);
    HP_INFO("structured-jvm-log-bridge: installed on _tty slot=%d orig=%p", slot,
            (void*)g_orig_write);
    return true;
}

static void uninstall_patch() {
    if (g_drain_thread) {
        g_stop_drain.store(true, std::memory_order_release);
        pthread_join(g_drain_thread, nullptr);
        g_drain_thread = 0;
    }
    // shutdown(), not revert(): g_patch is a file-scope static, so its
    // destructor fires during CRT teardown after the hotpatch registry may be
    // destroyed.  shutdown() reverts AND disarms the destructor.
    // g_orig_write is deliberately left set: another thread may still be
    // inside hooked_write (it loaded the fake vtable just before the revert)
    // and must be able to forward to the original.
    if (g_patch.is_active()) g_patch.shutdown();
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    if (!install_patch()) return;
    g_stop_drain.store(false, std::memory_order_relaxed);
    if (pthread_create(&g_drain_thread, nullptr, drain_main, nullptr) != 0) {
        HP_ERR("structured-jvm-log-bridge: failed to start drain thread");
        g_drain_thread = 0;
    }
}

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* env, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;

    // A foreign class named Demo may lack our natives / recordLog: never let
    // the pending exception escape the JVMTI callback.
    if (env->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0]))) !=
        JNI_OK) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        HP_ERR("structured-jvm-log-bridge: RegisterNatives on Demo failed — counters unavailable");
    }
    jmethodID emit = env->GetStaticMethodID(
        klass, "recordLog", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!emit) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        HP_ERR("structured-jvm-log-bridge: Demo.recordLog not found — records stay buffered");
        return;
    }
    // Publish the method before the class: drain_buffer() checks both.
    g_emit_method = emit;
    g_demo_class = (jclass)env->NewGlobalRef(klass);
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv* env) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    uninstall_patch();
    if (g_demo_class && env) {
        env->DeleteGlobalRef(g_demo_class);
        g_demo_class = nullptr;
    }
    g_emit_method = nullptr;
    HP_INFO("structured-jvm-log-bridge: reverted on VMDeath (seen=%llu emitted=%llu dropped=%llu "
            "structured=%llu unstructured=%llu)",
            (unsigned long long)g_seen.load(), (unsigned long long)g_emitted.load(),
            (unsigned long long)g_dropped.load(), (unsigned long long)g_structured.load(),
            (unsigned long long)g_unstructured.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    g_vm = vm;
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) {
        HP_ERR("structured-jvm-log-bridge: JVMTI unavailable");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath = on_vm_death;
    if (!hp::setup_events(g_jvmti, "structured-jvm-log-bridge", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
