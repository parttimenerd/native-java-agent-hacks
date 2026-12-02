/*
 * jit-suppressor: prevents named classes or methods from being JIT-compiled by
 * calling Method::set_not_compilable() on each method via JVMTI.
 *
 * Technique:
 *   CompileQueue::add() is NOT a virtual method (no vtable on CompileQueue), so
 *   InstanceVtablePatch cannot be used.  Instead, we go directly to the source:
 *   Method::set_not_compilable(reason, comp_level=-1, report=false) sets two flag
 *   bits (0x100 and 0x200) in Method::_flags at offset 0x30, which makes
 *   CompileBroker::compilation_is_prohibited() return true for every compile
 *   attempt on that method — equivalent to -XX:CompileCommand=exclude at runtime.
 *
 *   jmethodID in HotSpot is Method** (indirect pointer).  Dereferencing once gives
 *   the Method* on which we call set_not_compilable.
 *
 *   allow() reverses the suppression by clearing bits 0x100 and 0x200 (bits 8 and 9)
 *   atomically from Method+0x30.
 *
 * Java API (registered via JVMTI ClassPrepare on JitSuppressor):
 *   suppress(String classInternalName)
 *   suppress(String classInternalName, String methodName)
 *   allow(String classInternalName)
 *   isSuppressed(String classInternalName)
 *
 * Suppression of future-loaded classes: when a class appears in ClassPrepare and
 * its name is in the suppression set, all its methods are immediately marked.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <mutex>
#include <stdint.h>
#include <atomic>

// ── Method::set_not_compilable / flag bits ────────────────────────────────────
//
// Verified via disassembly of SapMachine 25 aarch64 (Method layout is not in
// gHotSpotVMStructs, so the _flags offset is fixed per-JVM):
//   set_not_compilable(reason, comp_level=-1, report=false)
//     → atomically ORs (0x200 | 0x100) into *(uint32_t*)(method + 0x30)
//   is_not_compilable(comp_level=-1)
//     → returns 1 iff BOTH bit9 (0x200) AND bit8 (0x100) are set
//
// allow() clears both bits atomically.

static constexpr uint32_t NOT_COMPILABLE_BITS = 0x300u; // bits 8+9

// Method::set_not_compilable(const char* reason, int comp_level, bool report)
typedef void (*set_not_compilable_fn)(void* method, const char* reason, int comp_level,
                                      bool report);
static set_not_compilable_fn g_set_not_compilable = nullptr;

// ── jmethodID → Method* ───────────────────────────────────────────────────────
//
// JDK <= 25: jmethodID is Method** (double-pointer); dereference once.
// JDK >= 26: jmethodID is an opaque handle into JmethodIDTable; use
//            JmethodIDTable::resolve_jmethod_id(_jmethodID*) → Method*.
// We detect JDK 26+ at load time by probing for the resolve function.

typedef void* (*resolve_jmethod_id_fn)(_jmethodID*);
static resolve_jmethod_id_fn g_resolve_jmethod_id = nullptr;

static inline void* jmethodid_to_method(jmethodID mid) {
    if (!mid) return nullptr;
    if (g_resolve_jmethod_id) {
        // JDK 26+: JmethodIDTable::resolve_jmethod_id
        return g_resolve_jmethod_id(mid);
    }
    // JDK <= 25: direct Method** indirection
    return *reinterpret_cast<void**>(mid);
}

// ── Suppression sets ──────────────────────────────────────────────────────────

static std::mutex g_mu;
static std::atomic<int> g_suppressed_count{0};
// Whole-class suppressions (internal name with '/')
static std::unordered_set<std::string> g_suppressed_classes;
// Per-method suppressions key: "ClassName/methodName"
static std::unordered_set<std::string> g_suppressed_methods;

static bool is_class_suppressed(const std::string& klass) {
    // Must lock: java_allow() erases from this set on other threads; an unlocked
    // concurrent find() walks torn hash buckets (observed SIGSEGV, toggle storm).
    std::lock_guard<std::mutex> lk(g_mu);
    return g_suppressed_classes.count(klass) > 0;
}

// ── Apply suppression to loaded class methods ──────────────────────────────

static jvmtiEnv* g_jvmti = nullptr;

static void apply_class_suppression(JNIEnv* jni, jclass klass) {
    if (!g_set_not_compilable) return;

    jint method_count = 0;
    jmethodID* methods = nullptr;
    if (g_jvmti->GetClassMethods(klass, &method_count, &methods) != JVMTI_ERROR_NONE) return;

    // Get class signature for method-level suppression check
    char* sig = nullptr;
    g_jvmti->GetClassSignature(klass, &sig, nullptr);
    std::string klass_name;
    if (sig) {
        // Convert "LFoo/Bar;" -> "Foo/Bar"
        klass_name = sig;
        if (!klass_name.empty() && klass_name[0] == 'L') klass_name = klass_name.substr(1);
        if (!klass_name.empty() && klass_name.back() == ';') klass_name.pop_back();
        g_jvmti->Deallocate((unsigned char*)sig);
    }

    bool whole_class = is_class_suppressed(klass_name);

    for (jint i = 0; i < method_count; i++) {
        jmethodID mid = methods[i];
        if (!mid) continue;

        bool suppress_this = whole_class;
        if (!suppress_this && !klass_name.empty()) {
            // Check per-method suppression
            char* mname = nullptr;
            if (g_jvmti->GetMethodName(mid, &mname, nullptr, nullptr) == JVMTI_ERROR_NONE &&
                mname) {
                std::string key = klass_name + "/" + mname;
                g_jvmti->Deallocate((unsigned char*)mname);
                std::lock_guard<std::mutex> lk(g_mu);
                suppress_this = g_suppressed_methods.count(key) > 0;
            }
        }

        if (suppress_this) {
            void* method_ptr = jmethodid_to_method(mid);
            if (method_ptr) {
                // Count only real transitions: repeated suppress() calls must not
                // inflate the VMDeath tally (bits are idempotent).
                auto* flags = reinterpret_cast<std::atomic<uint32_t>*>((char*)method_ptr + 0x30);
                bool already = (flags->load(std::memory_order_relaxed) & NOT_COMPILABLE_BITS) ==
                               NOT_COMPILABLE_BITS;
                g_set_not_compilable(method_ptr, "jit-suppressor", -1, false);
                if (!already) {
                    g_suppressed_count.fetch_add(1, std::memory_order_relaxed);
                    HP_INFO("jit-suppressor: marked not-compilable %s (method_ptr=%p)",
                            klass_name.c_str(), method_ptr);
                }
            }
        }
    }
    g_jvmti->Deallocate((unsigned char*)methods);
}

static void apply_suppression_by_name(JNIEnv* jni, const std::string& klass_name) {
    // Find the class by name and apply suppression to currently loaded class
    std::string jni_name = klass_name; // '/' separators are correct for FindClass
    jclass klass = jni->FindClass(jni_name.c_str());
    if (!klass) {
        jni->ExceptionClear();
        HP_INFO("jit-suppressor: class %s not yet loaded, will suppress on ClassPrepare",
                klass_name.c_str());
        return;
    }
    apply_class_suppression(jni, klass);
    jni->DeleteLocalRef(klass);
}

static void apply_allow_by_name(JNIEnv* jni, const std::string& klass_name) {
    std::string jni_name = klass_name;
    jclass klass = jni->FindClass(jni_name.c_str());
    if (!klass) {
        jni->ExceptionClear();
        return;
    }

    jint method_count = 0;
    jmethodID* methods = nullptr;
    if (g_jvmti->GetClassMethods(klass, &method_count, &methods) != JVMTI_ERROR_NONE) {
        jni->DeleteLocalRef(klass);
        return;
    }

    for (jint i = 0; i < method_count; i++) {
        void* method_ptr = jmethodid_to_method(methods[i]);
        if (!method_ptr) continue;
        // Atomically clear not-compilable bits
        uint32_t* flags = reinterpret_cast<uint32_t*>((char*)method_ptr + 0x30);
        auto* atomic_flags = reinterpret_cast<std::atomic<uint32_t>*>(flags);
        uint32_t old_val, new_val;
        do {
            old_val = atomic_flags->load(std::memory_order_relaxed);
            new_val = old_val & ~NOT_COMPILABLE_BITS;
        } while (!atomic_flags->compare_exchange_strong(old_val, new_val, std::memory_order_seq_cst,
                                                        std::memory_order_relaxed));
        std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    HP_INFO("jit-suppressor: re-allowed %s (%d methods)", klass_name.c_str(), method_count);
    g_jvmti->Deallocate((unsigned char*)methods);
    jni->DeleteLocalRef(klass);
}

// ── Java native API ───────────────────────────────────────────────────────────

// All entry points must reject null jstrings: GetStringUTFChars(nullptr) crashes
// the JVM (SIGSEGV in jni_GetStringUTFChars — reproduced). Throw NPE instead.
static bool null_check(JNIEnv* env, jstring s, const char* what) {
    if (s) return false;
    env->ThrowNew(env->FindClass("java/lang/NullPointerException"), what);
    return true;
}

static void JNICALL java_suppress1(JNIEnv* env, jclass, jstring cls) {
    if (null_check(env, cls, "classInternalName")) return;
    const char* c = env->GetStringUTFChars(cls, nullptr);
    if (!c) return; // OOM pending
    std::string klass_name(c);
    env->ReleaseStringUTFChars(cls, c);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_suppressed_classes.insert(klass_name);
    }
    HP_INFO("jit-suppressor: suppress class %s", klass_name.c_str());
    apply_suppression_by_name(env, klass_name);
}

static void JNICALL java_suppress2(JNIEnv* env, jclass, jstring cls, jstring meth) {
    if (null_check(env, cls, "classInternalName")) return;
    if (null_check(env, meth, "methodName")) return;
    const char* c = env->GetStringUTFChars(cls, nullptr);
    if (!c) return; // OOM pending
    const char* m = env->GetStringUTFChars(meth, nullptr);
    if (!m) { // OOM pending
        env->ReleaseStringUTFChars(cls, c);
        return;
    }
    std::string klass_name(c);
    std::string key = klass_name + "/" + std::string(m);
    env->ReleaseStringUTFChars(cls, c);
    env->ReleaseStringUTFChars(meth, m);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_suppressed_methods.insert(key);
    }
    HP_INFO("jit-suppressor: suppress method %s", key.c_str());
    // Apply per-method suppression to currently loaded class
    std::string jni_name = klass_name;
    jclass klass = env->FindClass(jni_name.c_str());
    if (klass) {
        apply_class_suppression(env, klass);
        env->DeleteLocalRef(klass);
    } else {
        env->ExceptionClear();
    }
}

static void JNICALL java_allow(JNIEnv* env, jclass, jstring cls) {
    if (null_check(env, cls, "classInternalName")) return;
    const char* c = env->GetStringUTFChars(cls, nullptr);
    if (!c) return; // OOM pending
    std::string klass_name(c);
    env->ReleaseStringUTFChars(cls, c);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_suppressed_classes.erase(klass_name);
        // Also remove per-method entries for this class
        std::string prefix = klass_name + "/";
        for (auto it = g_suppressed_methods.begin(); it != g_suppressed_methods.end();) {
            if (it->substr(0, prefix.size()) == prefix)
                it = g_suppressed_methods.erase(it);
            else
                ++it;
        }
    }
    HP_INFO("jit-suppressor: allow %s", klass_name.c_str());
    apply_allow_by_name(env, klass_name);
}

static jboolean JNICALL java_is_suppressed(JNIEnv* env, jclass, jstring cls) {
    if (null_check(env, cls, "classInternalName")) return JNI_FALSE;
    const char* c = env->GetStringUTFChars(cls, nullptr);
    if (!c) return JNI_FALSE; // OOM pending
    bool result;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        result = g_suppressed_classes.count(c) > 0;
    }
    env->ReleaseStringUTFChars(cls, c);
    return result ? JNI_TRUE : JNI_FALSE;
}

static const JNINativeMethod kMethods[] = {
    {const_cast<char*>("suppress"), const_cast<char*>("(Ljava/lang/String;)V"),
     (void*)java_suppress1},
    {const_cast<char*>("suppress"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"),
     (void*)java_suppress2},
    {const_cast<char*>("allow"), const_cast<char*>("(Ljava/lang/String;)V"), (void*)java_allow},
    {const_cast<char*>("isSuppressed"), const_cast<char*>("(Ljava/lang/String;)Z"),
     (void*)java_is_suppressed},
};

static hp::NativeRegistrar g_natives("LJitSuppressor;", kMethods,
                                     (int)(sizeof(kMethods) / sizeof(kMethods[0])));

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    // Convert "LFoo/Bar;" → "Foo/Bar"
    std::string klass_name(sig);
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!klass_name.empty() && klass_name[0] == 'L') klass_name = klass_name.substr(1);
    if (!klass_name.empty() && klass_name.back() == ';') klass_name.pop_back();

    // Check if this is JitSuppressor itself — register natives (checked helper:
    // leaves no pending exception on failure, logs HP_ERR).
    if (klass_name == "JitSuppressor") {
        HP_INFO("jit-suppressor: registering JitSuppressor natives");
        g_natives.on_class_prepare(g_jvmti, jni, klass);
        return;
    }

    // Check if this class or any of its methods are in the suppression set
    bool whole_class = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        whole_class = g_suppressed_classes.count(klass_name) > 0;
    }

    if (whole_class) {
        HP_INFO("jit-suppressor: suppressing newly loaded class %s", klass_name.c_str());
        apply_class_suppression(jni, klass);
        return;
    }

    // Check if any per-method suppression applies
    std::string prefix = klass_name + "/";
    bool has_method_suppression = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (const auto& key : g_suppressed_methods) {
            if (key.substr(0, prefix.size()) == prefix) {
                has_method_suppression = true;
                break;
            }
        }
    }
    if (has_method_suppression) {
        apply_class_suppression(jni, klass);
    }
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    // JDK >= 26: jmethodID is an opaque JmethodIDTable handle, not Method**.
    // Try to find Method::resolve_jmethod_id — present in JDK 26+ only.
    g_resolve_jmethod_id = (resolve_jmethod_id_fn)hp::find_fn_by_demangled(
        HP_FN_ARGS(Method, resolve_jmethod_id, _jmethodID*));
    if (g_resolve_jmethod_id) {
        HP_INFO("jit-suppressor: Method::resolve_jmethod_id found — JDK 26+ jmethodID mode");
    } else {
        HP_INFO("jit-suppressor: resolve_jmethod_id absent — using JDK <=25 Method** mode");
    }

    // Resolve Method::set_not_compilable
    g_set_not_compilable = (set_not_compilable_fn)hp::find_fn_by_demangled(
        HP_FN_ARGS(Method, set_not_compilable, char const*, int, bool));
    if (!g_set_not_compilable) {
        HP_ERR("jit-suppressor: Method::set_not_compilable not found — agent disabled");
    } else {
        HP_INFO("jit-suppressor: Method::set_not_compilable resolved @ %p",
                (void*)g_set_not_compilable);
    }
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    // Note: no dispatch patches to revert here — the agent only sets
    // per-method not-compilable flags, which die with the JVM itself.
    HP_INFO("jit-suppressor: VM shutting down (%d method(s) marked not-compilable)",
            g_suppressed_count.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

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

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    on_vm_death(nullptr, nullptr);
}
