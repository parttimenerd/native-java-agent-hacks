/*
 * math_live_agent — intercepts Math.min(int,int), Math.max(int,int),
 * Math.abs(int), Math.floor(double) and Math.random() via Method* surgery, and
 * serves a live browser UI on http://localhost:<port> (default 7654) for
 * switching the patches at run time.
 *
 * Technique (no debugger APIs, no bytecode changes):
 *   1. Read the byte offsets of Method::_i2i_entry and
 *      Method::_from_interpreted_entry from gHotSpotVMStructs.
 *   2. Turn each target jmethodID into its Method* with the private libjvm
 *      function Method::checked_resolve_jmethod_id (found with hp:: symbol
 *      lookup).
 *   3. Generate per-method machine-code stubs (aarch64_stubs.cpp or
 *      x86_64_stubs.cpp, chosen at build time) that compute the
 *      patched result straight from the Java expression stack and return like
 *      an interpreted method would.
 *   4. Point both entry fields at the stub for the current mode. Switching a
 *      mode is a single atomic pointer store per field.
 *   5. On VMDeath / Agent_OnUnload restore the original entry points.
 *
 * Interpreter-only: once the JIT compiles (or inlines) a call site it no longer
 * goes through _from_interpreted_entry. `make run-xint` makes the patches
 * apply everywhere.
 *
 * HTTP API (loopback only, see README):
 *   GET  /         embedded browser UI (ui_html.h)
 *   GET  /status   JSON: modes, override, call counters
 *   POST /control  JSON command, e.g. {"method":"setMinMode","arg":1}
 *
 * Options: -agentpath:libmath_live.{dylib,so}[=port=NNNN]
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia; OpenJDK 25 Linux x86_64.
 */

#if defined(__aarch64__)
#include "aarch64_stubs.h"
#elif defined(__x86_64__)
#include "x86_64_stubs.h"
#else
#error "math-live supports aarch64 and x86_64 only"
#endif
#include "http_server.h"
#include "math_live.h"
#include "ui_html.h"

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "hotpatch/jit_memory.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <jni.h>
#include <jvmti.h>
#include <pthread.h>
#include <string>
#include <unistd.h>

using namespace ml;

static constexpr int kDefaultPort = 7654;

// ─────────────────────────────────────────────────────────────────────────────
// The intercepted methods
// ─────────────────────────────────────────────────────────────────────────────
struct MethodInfo {
    const char* name;        // java.lang.Math method name (also the /status key)
    const char* sig;         // JNI signature
    int max_mode;            // highest Mode this method offers
    const char* set_command; // /control command that sets its mode (nullptr: none)
};

static const MethodInfo kMethods[N_METHODS] = {
    /* MIN    */ {"min", "(II)I", MODE_SWAPPED, "setMinMode"},
    /* MAX    */ {"max", "(II)I", MODE_SWAPPED, "setMaxMode"},
    /* RANDOM */ {"random", "()D", MODE_NORMAL, nullptr}, // controlled by the override flag
    /* ABS    */ {"abs", "(I)I", MODE_RETURN_ZERO, "setAbsMode"},
    /* FLOOR  */ {"floor", "(D)D", MODE_RETURN_ZERO, "setFloorMode"},
};

// ─────────────────────────────────────────────────────────────────────────────
// State shared with the generated stubs and the HTTP thread
// ─────────────────────────────────────────────────────────────────────────────
static std::atomic<int> g_mode[N_METHODS] = {};      // current Mode per method
static std::atomic<int64_t> g_calls[N_METHODS] = {}; // bumped by the stubs
static std::atomic<bool> g_random_override{false};   // read by the random stub
static std::atomic<double> g_random_value{0.42};     // read by the random stub

// ─────────────────────────────────────────────────────────────────────────────
// Method* surgery
// ─────────────────────────────────────────────────────────────────────────────

// Byte offsets inside Method, read from gHotSpotVMStructs at load time.
static int g_off_i2i_entry = -1;
static int g_off_from_interpreted_entry = -1;

using resolve_fn_t = void* (*)(jmethodID);
static resolve_fn_t g_resolve_jmethod_id = nullptr; // Method::checked_resolve_jmethod_id

struct MethodPatch {
    void* method = nullptr;           // Method* in Metaspace; non-null once patched
    void* orig_i2i = nullptr;         // saved Method::_i2i_entry
    void* orig_from_interp = nullptr; // saved Method::_from_interpreted_entry
    void* page = nullptr;             // executable page holding the stubs
    StubSet stubs;
};

// g_patches and every entry-point write are guarded by g_patch_lock: VMInit
// installs, the HTTP thread switches modes, VMDeath reverts.
static pthread_mutex_t g_patch_lock = PTHREAD_MUTEX_INITIALIZER;
static MethodPatch g_patches[N_METHODS];
static bool g_reverted = false; // after cleanup no further patching is allowed
static std::atomic<int> g_patched_count{0};

struct PatchLock {
    PatchLock() { pthread_mutex_lock(&g_patch_lock); }
    ~PatchLock() { pthread_mutex_unlock(&g_patch_lock); }
};

static void** entry_field(void* method, int offset) {
    return (void**)((uint8_t*)method + offset);
}

// Read Method::_i2i_entry / _from_interpreted_entry offsets from gHotSpotVMStructs.
static bool read_method_offsets() {
    void* structs = hp::find_symbol("libjvm", hp::syms::vmstructs);
    void* stride_p = hp::find_symbol("libjvm", hp::syms::vmstructs_entry_stride);
    void* type_off_p = hp::find_symbol("libjvm", hp::syms::vmstructs_type_name_offset);
    void* field_off_p = hp::find_symbol("libjvm", hp::syms::vmstructs_field_name_offset);
    void* offset_off_p = hp::find_symbol("libjvm", hp::syms::vmstructs_offset_offset);
    if (!structs || !stride_p || !type_off_p || !field_off_p || !offset_off_p) {
        fprintf(stderr, "math_live: failed to locate gHotSpotVMStructs metadata\n");
        return false;
    }

    const uint64_t stride = *(uint64_t*)stride_p;
    const uint64_t type_off = *(uint64_t*)type_off_p;
    const uint64_t field_off = *(uint64_t*)field_off_p;
    const uint64_t offset_off = *(uint64_t*)offset_off_p;
    // The table ends with an entry whose type and field names are null.
    for (uintptr_t e = *(uintptr_t*)structs;; e += stride) {
        const char* type = *(const char**)(e + type_off);
        const char* field = *(const char**)(e + field_off);
        if (!type || !field) break;
        if (strcmp(type, "Method") != 0) continue;
        int off = (int)*(uint64_t*)(e + offset_off);
        if (strcmp(field, "_i2i_entry") == 0) g_off_i2i_entry = off;
        if (strcmp(field, "_from_interpreted_entry") == 0) g_off_from_interpreted_entry = off;
    }

    if (g_off_i2i_entry < 0 || g_off_from_interpreted_entry < 0) {
        fprintf(stderr,
                "math_live: could not find Method entry offsets in vmStructs "
                "(_i2i=%d _from_interp=%d)\n",
                g_off_i2i_entry, g_off_from_interpreted_entry);
        return false;
    }
    fprintf(stderr, "math_live: Method::_i2i_entry at +%d, _from_interpreted_entry at +%d\n",
            g_off_i2i_entry, g_off_from_interpreted_entry);
    return true;
}

// Point both interpreter entries of method m at the stub for its current mode.
// Metaspace is ordinary writable memory, so no mprotect is needed.
static void apply_mode_locked(int m) {
    MethodPatch& mp = g_patches[m];
    if (!mp.method || g_reverted) return;
    int mode = g_mode[m].load();
    void* target = mp.stubs.by_mode[mode];
    if (!target) target = mp.stubs.by_mode[MODE_NORMAL];
    hp::write_ptr_atomic(entry_field(mp.method, g_off_i2i_entry), target);
    hp::write_ptr_atomic(entry_field(mp.method, g_off_from_interpreted_entry), target);
    fprintf(stderr, "math_live: %s mode=%d → stub %p\n", kMethods[m].name, mode, target);
}

// Generate stubs for every not-yet-patched method and switch it over.
static void install_patches(JNIEnv* env) {
    jclass math = env->FindClass("java/lang/Math");
    if (!math) {
        env->ExceptionClear();
        return;
    }
    for (int m = 0; m < N_METHODS; m++) {
        {
            PatchLock lock;
            if (g_patches[m].method || g_reverted) continue;
        }
        const MethodInfo& info = kMethods[m];
        jmethodID mid = env->GetStaticMethodID(math, info.name, info.sig);
        if (!mid) {
            env->ExceptionClear();
            continue;
        }
        void* method = g_resolve_jmethod_id(mid);
        if (!method) {
            fprintf(stderr, "math_live: resolve_jmethod_id(%s) returned null\n", info.name);
            continue;
        }

        MethodPatch mp;
        mp.method = method;
        mp.orig_i2i = *entry_field(method, g_off_i2i_entry);
        mp.orig_from_interp = *entry_field(method, g_off_from_interpreted_entry);
        mp.page = hp::alloc_jit_page(kStubPageSize);
        if (!mp.page) continue;
        StubInputs in{&g_calls[m], &g_random_override, &g_random_value, mp.orig_i2i};
        hp::jit_write_begin(mp.page, kStubPageSize);
        bool built = build_stubs((MathMethod)m, (uint8_t*)mp.page, in, &mp.stubs);
        hp::jit_write_end(mp.page, kStubPageSize);
        if (!built) {
            fprintf(stderr, "math_live: stub generation for Math.%s failed\n", info.name);
            hp::free_jit_page(mp.page, kStubPageSize);
            continue;
        }

        PatchLock lock;
        if (g_patches[m].method || g_reverted) { // lost a race; never published
            hp::free_jit_page(mp.page, kStubPageSize);
            continue;
        }
        g_patches[m] = mp;
        apply_mode_locked(m);
        g_patched_count.fetch_add(1);
        fprintf(stderr, "math_live: patched Math.%s%s — Method* %p\n", info.name, info.sig, method);
    }
    env->DeleteLocalRef(math);
}

// Restore every original entry point; returns how many methods were restored.
// The stub pages stay mapped on purpose: another thread may still be executing
// a stub it entered just before the restore.
static int revert_patches() {
    PatchLock lock;
    g_reverted = true;
    int restored = 0;
    for (MethodPatch& mp : g_patches) {
        if (!mp.method) continue;
        hp::write_ptr_atomic(entry_field(mp.method, g_off_i2i_entry), mp.orig_i2i);
        hp::write_ptr_atomic(entry_field(mp.method, g_off_from_interpreted_entry),
                             mp.orig_from_interp);
        mp.method = nullptr;
        restored++;
    }
    g_patched_count.store(0);
    return restored;
}

// ─────────────────────────────────────────────────────────────────────────────
// POST /control commands and GET /status
// ─────────────────────────────────────────────────────────────────────────────

// Minimal JSON field access for the flat objects the UI sends. Returns a
// pointer to the first character of the value of "key", or nullptr.
static const char* json_value(const std::string& body, const char* key) {
    std::string quoted = std::string("\"") + key + "\"";
    size_t at = body.find(quoted);
    if (at == std::string::npos) return nullptr;
    const char* p = body.c_str() + at + quoted.size();
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != ':') return nullptr;
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

static bool json_string(const std::string& body, const char* key, char* out, size_t cap) {
    const char* p = json_value(body, key);
    if (!p || *p != '"') return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap)
        out[i++] = *p++;
    out[i] = '\0';
    return *p == '"';
}

static bool json_long(const std::string& body, const char* key, long* out) {
    const char* p = json_value(body, key);
    if (!p) return false;
    char* end = nullptr;
    errno = 0;
    long v = strtol(p, &end, 10);
    if (errno || end == p) return false;
    *out = v;
    return true;
}

static bool json_double(const std::string& body, const char* key, double* out) {
    const char* p = json_value(body, key);
    if (!p) return false;
    char* end = nullptr;
    double v = strtod(p, &end);
    if (end == p || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

static bool json_bool(const std::string& body, const char* key, bool* out) {
    const char* p = json_value(body, key);
    if (!p) return false;
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

// Execute one control command; returns the JSON reply ({"ok":true} or {"error":...}).
static std::string handle_control(const std::string& body) {
    char cmd[64];
    if (!json_string(body, "method", cmd, sizeof cmd)) return "{\"error\":\"missing method\"}";

    for (int m = 0; m < N_METHODS; m++) {
        if (!kMethods[m].set_command || strcmp(cmd, kMethods[m].set_command) != 0) continue;
        long mode;
        if (!json_long(body, "arg", &mode) || mode < MODE_NORMAL || mode > kMethods[m].max_mode)
            return "{\"error\":\"invalid mode\"}";
        PatchLock lock;
        g_mode[m].store((int)mode);
        apply_mode_locked(m);
        return "{\"ok\":true}";
    }
    if (strcmp(cmd, "setRandomOverride") == 0) {
        bool enabled;
        double value = g_random_value.load();
        if (!json_bool(body, "enabled", &enabled)) return "{\"error\":\"invalid enabled\"}";
        if (json_value(body, "value") && !json_double(body, "value", &value))
            return "{\"error\":\"invalid value\"}";
        g_random_value.store(value); // value first, so the stub never sees a stale one
        g_random_override.store(enabled);
        return "{\"ok\":true}";
    }
    if (strcmp(cmd, "resetCounters") == 0) {
        for (auto& c : g_calls)
            c.store(0);
        return "{\"ok\":true}";
    }
    return "{\"error\":\"unknown method\"}";
}

static std::string status_json() {
    char buf[512];
    snprintf(buf, sizeof buf,
             "{\"agent_loaded\":true,\"patched_methods\":%d,"
             "\"min_mode\":%d,\"max_mode\":%d,\"abs_mode\":%d,\"floor_mode\":%d,"
             "\"random_override\":%s,\"random_value\":%.6f,"
             "\"calls\":{\"min\":%lld,\"max\":%lld,\"random\":%lld,\"abs\":%lld,\"floor\":%lld}}",
             g_patched_count.load(), g_mode[MIN].load(), g_mode[MAX].load(), g_mode[ABS].load(),
             g_mode[FLOOR].load(), g_random_override.load() ? "true" : "false",
             g_random_value.load(), (long long)g_calls[MIN].load(), (long long)g_calls[MAX].load(),
             (long long)g_calls[RANDOM].load(), (long long)g_calls[ABS].load(),
             (long long)g_calls[FLOOR].load());
    return buf;
}

// A browser always sends Origin on cross-site POSTs; only accept our own page
// so another website cannot flip patches (CSRF). Non-browser clients send no
// Origin and are allowed.
static bool origin_allowed(int port, const std::string& origin) {
    if (origin.empty()) return true;
    char a[64], b[64];
    snprintf(a, sizeof a, "http://localhost:%d", port);
    snprintf(b, sizeof b, "http://127.0.0.1:%d", port);
    return origin == a || origin == b;
}

static void handle_http(int port, const HttpRequest& req, HttpResponse* resp) {
    const std::string& path = req.path;
    const bool get = req.method == "GET";
    if (req.method == "OPTIONS") {
        resp->status = 204;
    } else if ((path == "/" || path == "/index.html") && get) {
        resp->content_type = "text/html; charset=utf-8";
        resp->body = index_html();
    } else if (path == "/status" && get) {
        resp->content_type = "application/json";
        resp->body = status_json();
    } else if (path == "/control" && req.method == "POST") {
        if (!origin_allowed(port, req.origin)) {
            resp->status = 403;
            resp->body = "cross-origin request rejected\n";
            return;
        }
        resp->content_type = "application/json";
        resp->body = handle_control(req.body);
    } else if (path == "/" || path == "/index.html" || path == "/status" || path == "/control") {
        resp->status = 405;
        resp->body = "method not allowed\n";
    } else {
        resp->status = 404;
        resp->body = "not found\n";
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI lifecycle
// ─────────────────────────────────────────────────────────────────────────────

// java.lang.Math is loaded and linked during VM bootstrap, so by VMInit every
// target Method* exists with its real interpreter entries (no ClassPrepare
// hook needed — patching before linking would be overwritten by
// Method::link_method anyway).
static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    install_patches(env);
}

// Shared by VMDeath and Agent_OnUnload (and by a second agent instance's
// VMDeath when loaded twice): stop the HTTP server first so no request can
// re-patch, then restore the entry points. Runs once.
static void cleanup() {
    static std::atomic<bool> done{false};
    if (done.exchange(true)) return;
    ml::http_stop_all();
    int restored = revert_patches();
    long long total = 0;
    for (auto& c : g_calls)
        total += c.load();
    fprintf(stderr, "math_live: VMDeath — %lld total calls intercepted, %d methods restored\n",
            total, restored);
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup();
}

// "port=N" → N; anything else invalid keeps the default (with a warning).
static int parse_port(const char* options) {
    if (!options || strncmp(options, "port=", 5) != 0) return kDefaultPort;
    const char* s = options + 5;
    char* end = nullptr;
    errno = 0;
    long p = strtol(s, &end, 10);
    if (errno || end == s || *end || p < 1 || p > 65535) {
        fprintf(stderr, "math_live: invalid port '%s' — keeping default %d\n", s, kDefaultPort);
        return kDefaultPort;
    }
    return (int)p;
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    fprintf(stderr, "math_live: agent loaded (pid=%d)\n", (int)getpid());
    const int port = parse_port(options);

    if (!read_method_offsets()) return JNI_ERR;
    g_resolve_jmethod_id = (resolve_fn_t)hp::find_fn_by_demangled(
        HP_FN_ARGS(Method, checked_resolve_jmethod_id, _jmethodID*));
    if (!g_resolve_jmethod_id) {
        fprintf(stderr, "math_live: cannot find Method::checked_resolve_jmethod_id\n");
        return JNI_ERR;
    }

    // Only lifecycle events — no capabilities, no debugger APIs.
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;
    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    if (!hp::setup_events(jvmti, "math_live", cbs, {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    // The UI is optional: if the port is taken the patches still work.
    ml::http_start(port, handle_http);
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup();
}
