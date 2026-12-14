/*
 * instruction_hooks.cpp — JVMTI/JNI agent glue for instruction-hooks.
 *
 * This file is only the wiring: it loads the agent, parses options, registers
 * the Java native API, and hands control to the two modules it coordinates:
 *
 *   instr_core   — discovery + hot-patching engine (resolves the interpreter
 *                  dispatch tables, enumerates codelets, installs/removes hooks)
 *   instr_server — loopback HTTP control panel (talks only to the core API)
 *
 * Lifecycle: Agent_OnLoad parses options -> VMInit resolves symbols (core_init)
 * and starts the panel (server_start) -> ClassPrepare binds the Java natives ->
 * VMDeath stops the panel and reverts every hook.
 *
 * Options:  -agentpath:libinstruction_hooks.{so,dylib}[=quiet|verbose,port=NNNN]
 *           default port 7655, bound to 127.0.0.1 only.
 *
 * Verified on: OpenJDK (Temurin) 25.0.1 Linux x86_64; SapMachine 26 macOS aarch64.
 */

#include "instr_core.h"
#include "instr_server.h"
#include "../../hotpatch/hotpatch.h"     // hp::parse_log_level, HP_INFO / HP_ERR
#include "../../hotpatch/hotpatch_jni.h" // hp::setup_events, hp::NativeRegistrar

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <atomic>

static jvmtiEnv* g_jvmti = nullptr;
static int g_port = 7655;

// ── Java native API (delegates straight to the core) ─────────────────────────
static std::atomic<bool> g_core_ok{false}; // set once core_init succeeded at VMInit

static void log_inert_once() {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
        HP_ERR("instruction-hooks: core not initialised — Java API is inert");
}

static void JNICALL java_discover(JNIEnv*, jclass) {
    if (!g_core_ok.load()) {
        log_inert_once();
        return;
    }
    ih::discover_dump();
}

// Resolve a Java opcode name to a bytecode number; -1 if inert, null, or unknown.
static int lookup_bc(JNIEnv* env, jstring op) {
    if (!g_core_ok.load()) {
        log_inert_once();
        return -1;
    }
    if (!op) return -1;
    const char* c = env->GetStringUTFChars(op, nullptr);
    if (!c) return -1; // OutOfMemoryError pending; let it propagate
    int bc = ih::name_to_bc(c);
    if (bc < 0) HP_ERR("unknown bytecode '%s'", c);
    env->ReleaseStringUTFChars(op, c);
    return bc;
}

static jboolean JNICALL java_hook(JNIEnv* env, jclass, jstring op) {
    int bc = lookup_bc(env, op);
    return (bc >= 0 && ih::add_print_hook(bc)) ? JNI_TRUE : JNI_FALSE;
}

static jlong JNICALL java_count(JNIEnv* env, jclass, jstring op) {
    int bc = lookup_bc(env, op);
    return bc >= 0 ? (jlong)ih::count(bc) : -1;
}

static void JNICALL java_unhookAll(JNIEnv*, jclass) {
    if (!g_core_ok.load()) {
        log_inert_once();
        return;
    }
    ih::revert_all();
}
static jint JNICALL java_port(JNIEnv*, jclass) {
    return (jint)ih::server_port();
}

static const JNINativeMethod kNatives[] = {
    {(char*)"discover", (char*)"()V", (void*)java_discover},
    {(char*)"hook", (char*)"(Ljava/lang/String;)Z", (void*)java_hook},
    {(char*)"count", (char*)"(Ljava/lang/String;)J", (void*)java_count},
    {(char*)"unhookAll", (char*)"()V", (void*)java_unhookAll},
    {(char*)"port", (char*)"()I", (void*)java_port},
};

static hp::NativeRegistrar g_natives("LInstructionHooks;", kNatives,
                                     sizeof(kNatives) / sizeof(kNatives[0]));

// ── JVMTI callbacks ──────────────────────────────────────────────────────────
static void JNICALL on_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    // The dispatch table is only populated once the interpreter is generated,
    // so resolve + start the panel here, not in Agent_OnLoad.
    if (!ih::core_init(hp::g_log_level)) {
        HP_ERR("instruction-hooks: core_init failed (unsupported JVM?) — agent is inert");
        return;
    }
    g_core_ok.store(true);
    if (!ih::server_start(g_port, hp::g_log_level))
        HP_ERR("instruction-hooks: control panel not started (port %d); Java API still works",
               g_port);
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    ih::server_stop();
    ih::revert_all();
    HP_INFO("VMDeath — interpreter dispatch tables restored");
}

// Parse comma-separated options; "port=NNNN" must be a full valid port number
// (an empty "port=" is invalid too).  Log-level keywords are handled by
// hp::parse_log_level.  False on a bad port.
static bool parse_port(const char* options) {
    if (!options) return true;
    const char* p = options;
    while (*p) {
        const char* e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len >= 5 && strncmp(p, "port=", 5) == 0) {
            char tmp[16];
            if (len - 5 >= sizeof tmp) return false;
            memcpy(tmp, p + 5, len - 5);
            tmp[len - 5] = '\0';
            char* end = nullptr;
            errno = 0;
            long v = strtol(tmp, &end, 10);
            if (errno != 0 || end == tmp || *end != '\0' || v < 1 || v > 65535) return false;
            g_port = (int)v;
        }
        if (!e) break;
        p = e + 1;
    }
    return true;
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (!parse_port(options)) {
        fprintf(stderr, "instruction-hooks: invalid port in options '%s'\n", options);
        return JNI_ERR;
    }

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        fprintf(stderr, "instruction-hooks: GetEnv failed\n");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.ClassPrepare = on_class_prepare;
    if (!hp::setup_events(g_jvmti, "instruction-hooks", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;

    HP_INFO("instruction-hooks agent loaded (port=%d)", g_port);
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr);
}
