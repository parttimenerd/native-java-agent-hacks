/*
 * jit-suppressor: keep named classes or methods out of the JIT at runtime —
 * a runtime -XX:CompileCommand=exclude, driven from Java.
 *
 * Java API (JitSuppressor.java; natives bound when the class is prepared):
 *   suppress(String classInternalName)                     every method of the class
 *   suppress(String classInternalName, String methodName)  every overload of one method
 *   allow(String classInternalName)                        undo suppress() for the class
 *   isSuppressed(String classInternalName)                 class-level suppression set?
 * Class names use '/' separators ("com/example/Foo", "Outer$Inner").
 *
 * Technique:
 *   CompileQueue::add() is non-virtual, so there is no vtable slot to patch.
 *   Instead the agent calls HotSpot's own Method::set_not_compilable(reason,
 *   CompLevel_all, report=false) on each target method. That sets the
 *   "not C1 compilable" and "not C2 compilable" bits in Method::_flags._status
 *   and CompileBroker refuses every later compile request. Compiled code that
 *   already exists keeps running until it is deoptimised.
 *
 *   Classes that are not loaded yet are handled from the ClassPrepare event,
 *   before any of their methods can run.
 *
 *   allow() and VMDeath clear those two bits again — only on methods this
 *   agent marked — with an atomic fetch_and on Method::_flags._status.
 *   That field is not in gHotSpotVMStructs; its offset is derived at load
 *   time from exported neighbours (hp::find_method_flags_offset).
 *
 *   jmethodID → Method*: JDK <= 25 jmethodID is a Method**; JDK 26+ resolves
 *   it through Method::resolve_jmethod_id (probed at VMInit).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux,
 *              SapMachine 26 aarch64 macOS.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "hotpatch/method_entry_patch.h"
#include "hotpatch/vmstructs.h"

#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_set>

// ── HotSpot internals ─────────────────────────────────────────────────────────

// MethodFlags status bits is_not_c2_compilable (1 << 8) | is_not_c1_compilable
// (1 << 9) — what set_not_compilable(CompLevel_all) sets
// (src/hotspot/share/oops/methodFlags.hpp, stable since JDK 21).
static constexpr uint32_t kNotCompilableBits = 0x300u;
static constexpr int kCompLevelAll = -1;

// void Method::set_not_compilable(const char* reason, int comp_level, bool report)
using SetNotCompilableFn = void (*)(void* method, const char* reason, int comp_level, bool report);
static SetNotCompilableFn g_set_not_compilable = nullptr;

// JDK 26+: Method* Method::resolve_jmethod_id(jmethodID)
using ResolveJmethodIdFn = void* (*)(_jmethodID*);
static ResolveJmethodIdFn g_resolve_jmethod_id = nullptr;

// Byte offset of Method::_flags._status. Not in gHotSpotVMStructs; derived
// structurally from its exported neighbours (hp::find_method_flags_offset),
// -1 if the layout check fails. Without it suppress() still works but allow()
// / the VMDeath revert cannot undo it.
static std::atomic<int> g_flags_offset{-1};

static void* method_of(jmethodID mid) {
    if (!mid) return nullptr;
    if (g_resolve_jmethod_id) return g_resolve_jmethod_id(mid);
    return *reinterpret_cast<void**>(mid);
}

static std::atomic<uint32_t>* u4_at(void* method, int offset) {
    return reinterpret_cast<std::atomic<uint32_t>*>(static_cast<char*>(method) + offset);
}

static void clear_not_compilable(void* method) {
    const int off = g_flags_offset.load(std::memory_order_acquire);
    if (method && off >= 0) u4_at(method, off)->fetch_and(~kNotCompilableBits);
}

static void mark_not_compilable(void* method) {
    g_set_not_compilable(method, "jit-suppressor", kCompLevelAll, false);
}

// ── Suppression state (guarded by g_mu) ───────────────────────────────────────

static jvmtiEnv* g_jvmti = nullptr;
static std::mutex g_mu;
static std::unordered_set<std::string> g_suppressed_classes; // "Foo/Bar"
static std::unordered_set<std::string> g_suppressed_methods; // "Foo/Bar/method"
static std::unordered_set<jmethodID> g_marked;               // methods we marked
static std::atomic<int> g_marked_total{0}; // methods ever marked (shutdown summary)

static bool has_method_entry_for(const std::string& klass) {
    const std::string prefix = klass + "/";
    for (const auto& key : g_suppressed_methods)
        if (key.compare(0, prefix.size(), prefix) == 0) return true;
    return false;
}

// "LFoo/Bar;" → "Foo/Bar" ("" if unavailable).
static std::string class_name_of(jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return {};
    std::string name(sig);
    g_jvmti->Deallocate(reinterpret_cast<unsigned char*>(sig));
    if (name.size() >= 2 && name.front() == 'L' && name.back() == ';')
        name = name.substr(1, name.size() - 2);
    return name;
}

static std::string method_name_of(jmethodID mid) {
    char* name = nullptr;
    if (g_jvmti->GetMethodName(mid, &name, nullptr, nullptr) != JVMTI_ERROR_NONE || !name)
        return {};
    std::string out(name);
    g_jvmti->Deallocate(reinterpret_cast<unsigned char*>(name));
    return out;
}

// Mark every method of `klass` that the suppression sets select.
static void apply_suppression(jclass klass) {
    if (!g_set_not_compilable) return;
    const std::string klass_name = class_name_of(klass);
    if (klass_name.empty()) return;

    jint count = 0;
    jmethodID* methods = nullptr;
    if (g_jvmti->GetClassMethods(klass, &count, &methods) != JVMTI_ERROR_NONE) return;

    for (jint i = 0; i < count; i++) {
        const std::string method_name = method_name_of(methods[i]);
        void* method = method_of(methods[i]);
        if (!method) continue;
        bool selected, newly_marked;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            selected = g_suppressed_classes.count(klass_name) ||
                       g_suppressed_methods.count(klass_name + "/" + method_name);
            newly_marked = selected && g_marked.insert(methods[i]).second;
        }
        if (!selected) continue;
        mark_not_compilable(method);
        if (newly_marked) {
            g_marked_total.fetch_add(1, std::memory_order_relaxed);
            HP_INFO("jit-suppressor: marked not-compilable %s.%s", klass_name.c_str(),
                    method_name.c_str());
        }
    }
    g_jvmti->Deallocate(reinterpret_cast<unsigned char*>(methods));
}

// Clear the bits on the methods of `klass` that we marked.
static void apply_allow(jclass klass) {
    jint count = 0;
    jmethodID* methods = nullptr;
    if (g_jvmti->GetClassMethods(klass, &count, &methods) != JVMTI_ERROR_NONE) return;
    int cleared = 0;
    for (jint i = 0; i < count; i++) {
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (!g_marked.erase(methods[i])) continue;
        }
        clear_not_compilable(method_of(methods[i]));
        ++cleared;
    }
    g_jvmti->Deallocate(reinterpret_cast<unsigned char*>(methods));
    HP_INFO("jit-suppressor: re-allowed %s (%d methods)", class_name_of(klass).c_str(), cleared);
}

// FindClass from a JitSuppressor native resolves through JitSuppressor's
// class loader. A class it cannot see (or that is not loaded yet) is picked
// up by ClassPrepare instead.
static jclass find_loaded_class(JNIEnv* env, const std::string& klass_name) {
    jclass klass = env->FindClass(klass_name.c_str());
    if (!klass) env->ExceptionClear();
    return klass;
}

// ── Java natives ──────────────────────────────────────────────────────────────

// Copy a jstring; throws NullPointerException for null (GetStringUTFChars(null)
// would crash the JVM). Returns false with an exception pending on failure.
static bool to_string(JNIEnv* env, jstring s, const char* what, std::string& out) {
    if (!s) {
        env->ThrowNew(env->FindClass("java/lang/NullPointerException"), what);
        return false;
    }
    const char* c = env->GetStringUTFChars(s, nullptr);
    if (!c) return false; // OutOfMemoryError pending
    out = c;
    env->ReleaseStringUTFChars(s, c);
    return true;
}

static void suppress_and_apply(JNIEnv* env, const std::string& klass_name) {
    if (jclass klass = find_loaded_class(env, klass_name)) {
        apply_suppression(klass);
        env->DeleteLocalRef(klass);
    } else {
        HP_INFO("jit-suppressor: %s not loaded yet — will suppress on ClassPrepare",
                klass_name.c_str());
    }
}

static void JNICALL java_suppress_class(JNIEnv* env, jclass, jstring cls) {
    std::string klass_name;
    if (!to_string(env, cls, "classInternalName", klass_name)) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_suppressed_classes.insert(klass_name);
    }
    HP_INFO("jit-suppressor: suppress class %s", klass_name.c_str());
    suppress_and_apply(env, klass_name);
}

static void JNICALL java_suppress_method(JNIEnv* env, jclass, jstring cls, jstring meth) {
    std::string klass_name, method_name;
    if (!to_string(env, cls, "classInternalName", klass_name)) return;
    if (!to_string(env, meth, "methodName", method_name)) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_suppressed_methods.insert(klass_name + "/" + method_name);
    }
    HP_INFO("jit-suppressor: suppress method %s.%s", klass_name.c_str(), method_name.c_str());
    suppress_and_apply(env, klass_name);
}

static void JNICALL java_allow(JNIEnv* env, jclass, jstring cls) {
    std::string klass_name;
    if (!to_string(env, cls, "classInternalName", klass_name)) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_suppressed_classes.erase(klass_name);
        const std::string prefix = klass_name + "/";
        for (auto it = g_suppressed_methods.begin(); it != g_suppressed_methods.end();)
            it = it->compare(0, prefix.size(), prefix) == 0 ? g_suppressed_methods.erase(it)
                                                            : std::next(it);
    }
    HP_INFO("jit-suppressor: allow %s", klass_name.c_str());
    if (g_flags_offset.load() < 0) {
        HP_ERR("jit-suppressor: Method::_flags offset unknown — cannot re-enable JIT for %s",
               klass_name.c_str());
        return;
    }
    if (jclass klass = find_loaded_class(env, klass_name)) {
        apply_allow(klass);
        env->DeleteLocalRef(klass);
    }
}

static jboolean JNICALL java_is_suppressed(JNIEnv* env, jclass, jstring cls) {
    std::string klass_name;
    if (!to_string(env, cls, "classInternalName", klass_name)) return JNI_FALSE;
    std::lock_guard<std::mutex> lk(g_mu);
    return g_suppressed_classes.count(klass_name) ? JNI_TRUE : JNI_FALSE;
}

static const JNINativeMethod kMethods[] = {
    {const_cast<char*>("suppress"), const_cast<char*>("(Ljava/lang/String;)V"),
     reinterpret_cast<void*>(java_suppress_class)},
    {const_cast<char*>("suppress"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"),
     reinterpret_cast<void*>(java_suppress_method)},
    {const_cast<char*>("allow"), const_cast<char*>("(Ljava/lang/String;)V"),
     reinterpret_cast<void*>(java_allow)},
    {const_cast<char*>("isSuppressed"), const_cast<char*>("(Ljava/lang/String;)Z"),
     reinterpret_cast<void*>(java_is_suppressed)},
};

static hp::NativeRegistrar g_natives("LJitSuppressor;", kMethods,
                                     static_cast<int>(sizeof(kMethods) / sizeof(kMethods[0])));

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    const std::string klass_name = class_name_of(klass);
    if (klass_name == "JitSuppressor") {
        HP_INFO("jit-suppressor: registering JitSuppressor natives");
        g_natives.on_class_prepare(g_jvmti, jni, klass);
        return;
    }
    bool wanted;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        wanted = g_suppressed_classes.count(klass_name) || has_method_entry_for(klass_name);
    }
    if (!wanted) return;
    HP_INFO("jit-suppressor: suppressing newly loaded class %s", klass_name.c_str());
    apply_suppression(klass);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    g_resolve_jmethod_id = reinterpret_cast<ResolveJmethodIdFn>(
        hp::find_fn_by_demangled(HP_FN_ARGS(Method, resolve_jmethod_id, _jmethodID*)));
    HP_INFO("jit-suppressor: %s", g_resolve_jmethod_id
                                      ? "Method::resolve_jmethod_id found — JDK 26+ jmethodID mode"
                                      : "resolve_jmethod_id absent — using JDK <=25 Method** mode");

    g_set_not_compilable = reinterpret_cast<SetNotCompilableFn>(
        hp::find_fn_by_demangled(HP_FN_ARGS(Method, set_not_compilable, char const*, int, bool)));
    if (!g_set_not_compilable)
        HP_ERR("jit-suppressor: Method::set_not_compilable not found — agent disabled");

    g_flags_offset.store(hp::find_method_flags_offset("jit-suppressor"));
    if (g_flags_offset.load() < 0)
        HP_ERR("jit-suppressor: allow() and the VMDeath revert are disabled");
    else
        HP_INFO("jit-suppressor: Method::_flags at +%d", g_flags_offset.load());
}

static std::atomic<bool> g_cleaned{false};

// Shared by VMDeath and Agent_OnUnload: clear the bits on every method we
// marked, so the JVM is left as we found it.
static void cleanup() {
    if (g_cleaned.exchange(true)) return;
    int reverted = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_flags_offset.load() >= 0) {
            for (jmethodID mid : g_marked) {
                clear_not_compilable(method_of(mid)); // null for an unloaded class
                ++reverted;
            }
        }
        g_marked.clear();
    }
    HP_INFO("jit-suppressor: VM shutting down (%d method(s) marked not-compilable, %d reverted)",
            g_marked_total.load(std::memory_order_relaxed), reverted);
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup();
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv(reinterpret_cast<void**>(&g_jvmti), JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiCapabilities caps{};
    caps.can_generate_all_class_hook_events = 1;
    if (!hp::add_capabilities(g_jvmti, "jit-suppressor", &caps)) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.ClassPrepare = on_class_prepare;
    if (!hp::setup_events(g_jvmti, "jit-suppressor", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;

    HP_INFO("jit-suppressor: agent loaded");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup();
}
