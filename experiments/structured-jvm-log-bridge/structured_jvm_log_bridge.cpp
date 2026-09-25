/*
 * structured-jvm-log-bridge — intercept JVM diagnostic writes flowing through
 * the global `tty` defaultStream object, parse simple `-Xlog` decorations when
 * present, and bridge structured records to Java via RegisterNatives.
 *
 * Scope is intentionally observation-only: the original write always runs.
 * A dedicated daemon drain thread performs JNI work so the hot-path hook avoids
 * re-entrant JVM calls.
 */

#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"

#include <atomic>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <time.h>
#include <unistd.h>

using write_fn_t = void (*)(void* self, const char* str, size_t len);

struct LogEntry {
    std::string level;
    std::string area;
    std::string message;
};

static constexpr size_t kBufferCapacity = 2048;

static JavaVM* g_vm = nullptr;
static jvmtiEnv* g_jvmti = nullptr;
static hp::InstanceVtablePatch g_patch;
static write_fn_t g_orig_write = nullptr;
static std::atomic<bool> g_installed{false};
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

static bool parse_xlog(const char* str, size_t len, std::string& out_level, std::string& out_area,
                       std::string& out_message) {
    if (!str || len == 0 || str[0] != '[') return false;

    const char* p = str;
    const char* end = str + len;
    std::string fields[3];
    int found = 0;
    while (p < end && *p == '[' && found < 3) {
        const char* close = (const char*)memchr(p, ']', (size_t)(end - p));
        if (!close) return false;
        fields[found++] = std::string(p + 1, close);
        p = close + 1;
    }
    if (found < 3) return false;
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;

    out_level = fields[1];
    out_area = fields[2];
    out_message.assign(p, end);
    return !out_level.empty() || !out_area.empty() || !out_message.empty();
}

static void push_entry(LogEntry&& entry) {
    pthread_mutex_lock(&g_buffer_lock);
    size_t w = g_write_index.load(std::memory_order_relaxed);
    size_t r = g_read_index.load(std::memory_order_relaxed);
    if (w - r < kBufferCapacity) {
        g_buffer[w % kBufferCapacity] = std::move(entry);
        g_write_index.store(w + 1, std::memory_order_release);
    } else {
        g_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    pthread_mutex_unlock(&g_buffer_lock);
}

static void hooked_write(void* self, const char* str, size_t len) {
    g_seen.fetch_add(1, std::memory_order_relaxed);

    LogEntry entry;
    if (parse_xlog(str, len, entry.level, entry.area, entry.message)) {
        g_structured.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_unstructured.fetch_add(1, std::memory_order_relaxed);
        // Guard: string(const char*, len) would read past the "" literal when
        // str is null — a literal isn't len bytes wide.
        if (str && len > 0) entry.message.assign(str, len);
    }
    push_entry(std::move(entry));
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
        jstring level = env->NewStringUTF(e.level.c_str());
        jstring area = env->NewStringUTF(e.area.c_str());
        jstring message = env->NewStringUTF(e.message.c_str());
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
    if (!g_patch.prepare(stream, HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long)))
        return false;
    int slot = hp::find_vtable_slot(HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));
    if (slot < 0) {
        HP_ERR("structured-jvm-log-bridge: failed to resolve defaultStream::write slot");
        return false;
    }
    void** orig_vptr = *(void***)stream;
    g_orig_write = (write_fn_t)orig_vptr[slot];
    g_patch.patch_slot(HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long),
                       (void*)hooked_write);
    g_patch.commit(stream);
    g_installed.store(true, std::memory_order_release);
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
    if (g_patch.is_active()) g_patch.shutdown();
    g_orig_write = nullptr;
    g_installed.store(false, std::memory_order_release);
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

    env->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
    g_demo_class = (jclass)env->NewGlobalRef(klass);
    g_emit_method = env->GetStaticMethodID(
        klass, "recordLog", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!g_emit_method) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        HP_ERR("structured-jvm-log-bridge: Demo.recordLog not found");
    }
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv* env) {
    uninstall_patch();
    if (g_demo_class) {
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
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall_patch();
}
