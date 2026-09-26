/*
 * hotpatch_jni.h — JNI native method registration helper.
 *
 * Separate from hotpatch.h so that agents without JNI natives don't pull in
 * this code. Include after hotpatch.h and jni.h/jvmti.h.
 *
 * Usage:
 *   static hp::NativeRegistrar g_natives("LDemo;", kNatives,
 *                                        sizeof(kNatives)/sizeof(kNatives[0]));
 *   // In your JVMTI ClassPrepare callback:
 *   g_natives.on_class_prepare(jvmti, jni, klass);
 */
#pragma once
#include <jvmti.h>
#include <jni.h>
#include <cstring>
#include <initializer_list>

namespace hp {

/// Human-readable name of a JVMTI event, for error messages.
inline const char* jvmti_event_name(jvmtiEvent e) {
    switch (e) {
    case JVMTI_EVENT_VM_INIT:
        return "VM_INIT";
    case JVMTI_EVENT_VM_DEATH:
        return "VM_DEATH";
    case JVMTI_EVENT_CLASS_PREPARE:
        return "CLASS_PREPARE";
    case JVMTI_EVENT_EXCEPTION:
        return "EXCEPTION";
    case JVMTI_EVENT_THREAD_START:
        return "THREAD_START";
    case JVMTI_EVENT_THREAD_END:
        return "THREAD_END";
    case JVMTI_EVENT_GARBAGE_COLLECTION_START:
        return "GARBAGE_COLLECTION_START";
    case JVMTI_EVENT_GARBAGE_COLLECTION_FINISH:
        return "GARBAGE_COLLECTION_FINISH";
    default:
        return "<unknown event>";
    }
}

/// Human-readable name of a JVMTI error code, for error messages.
inline const char* jvmti_error_name(jvmtiError e) {
    switch (e) {
    case JVMTI_ERROR_NONE:
        return "NONE";
    case JVMTI_ERROR_INVALID_THREAD:
        return "INVALID_THREAD";
    case JVMTI_ERROR_INVALID_EVENT_TYPE:
        return "INVALID_EVENT_TYPE";
    case JVMTI_ERROR_MUST_POSSESS_CAPABILITY:
        return "MUST_POSSESS_CAPABILITY";
    case JVMTI_ERROR_NOT_AVAILABLE:
        return "NOT_AVAILABLE";
    case JVMTI_ERROR_ILLEGAL_ARGUMENT:
        return "ILLEGAL_ARGUMENT";
    case JVMTI_ERROR_NULL_POINTER:
        return "NULL_POINTER";
    case JVMTI_ERROR_WRONG_PHASE:
        return "WRONG_PHASE";
    case JVMTI_ERROR_INTERNAL:
        return "INTERNAL";
    default:
        return "<unknown error>";
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Checked JVMTI glue.  Every Agent_OnLoad needs the same trio — capabilities,
// callbacks, notification modes — and dropping the return values turns a
// denied capability into a silent no-op agent.  These wrappers log
// "<agent>: <what> failed: <error name>" and return false so the caller can
// bail out of Agent_OnLoad with JNI_ERR.
// ─────────────────────────────────────────────────────────────────────────────

/// Request JVMTI capabilities (checked).
[[nodiscard]] inline bool add_capabilities(jvmtiEnv* jvmti, const char* agent,
                                           jvmtiCapabilities* caps) {
    if (!jvmti) {
        HP_ERR("%s: add_capabilities: null jvmtiEnv", agent);
        return false;
    }
    jvmtiError err = jvmti->AddCapabilities(caps);
    if (err != JVMTI_ERROR_NONE) {
        HP_ERR("%s: AddCapabilities failed: JVMTI_ERROR_%s (%d)", agent, jvmti_error_name(err),
               (int)err);
        return false;
    }
    return true;
}

/// Register the event callback table (checked).
[[nodiscard]] inline bool set_event_callbacks(jvmtiEnv* jvmti, const char* agent,
                                              const jvmtiEventCallbacks& cbs) {
    if (!jvmti) {
        HP_ERR("%s: set_event_callbacks: null jvmtiEnv", agent);
        return false;
    }
    jvmtiError err =
        jvmti->SetEventCallbacks(const_cast<jvmtiEventCallbacks*>(&cbs), (jint)sizeof(cbs));
    if (err != JVMTI_ERROR_NONE) {
        HP_ERR("%s: SetEventCallbacks failed: JVMTI_ERROR_%s (%d)", agent, jvmti_error_name(err),
               (int)err);
        return false;
    }
    return true;
}

/// Enable a set of JVMTI events (checked, fails on the first one that errors).
[[nodiscard]] inline bool enable_events(jvmtiEnv* jvmti, const char* agent,
                                        std::initializer_list<jvmtiEvent> events) {
    if (!jvmti) {
        HP_ERR("%s: enable_events: null jvmtiEnv", agent);
        return false;
    }
    for (jvmtiEvent e : events) {
        jvmtiError err = jvmti->SetEventNotificationMode(JVMTI_ENABLE, e, nullptr);
        if (err != JVMTI_ERROR_NONE) {
            HP_ERR("%s: failed to enable JVMTI_EVENT_%s: JVMTI_ERROR_%s (%d)", agent,
                   jvmti_event_name(e), jvmti_error_name(err), (int)err);
            return false;
        }
    }
    return true;
}

/// Register callbacks and enable events in one call.  Returns false (after
/// logging) if any step fails; typical use:
///   if (!hp::setup_events(g_jvmti, "my-agent", cbs,
///                         {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
///       return JNI_ERR;
[[nodiscard]] inline bool setup_events(jvmtiEnv* jvmti, const char* agent,
                                       const jvmtiEventCallbacks& cbs,
                                       std::initializer_list<jvmtiEvent> events) {
    return set_event_callbacks(jvmti, agent, cbs) && enable_events(jvmti, agent, events);
}

/// Registers JNI native methods for one class when it is prepared.
/// Declare at file scope. Call on_class_prepare() from your JVMTI ClassPrepare callback.
struct NativeRegistrar {
    const char* class_sig;
    const JNINativeMethod* methods;
    int count;

    NativeRegistrar(const char* sig, const JNINativeMethod* m, int n)
        : class_sig(sig), methods(m), count(n) {}

    /// Call from JVMTI ClassPrepare callback.
    void on_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jclass klass) const {
        char* sig = nullptr;
        if (jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
        bool match = (strcmp(sig, class_sig) == 0);
        jvmti->Deallocate((unsigned char*)sig);
        if (!match) return;
        if (jni->RegisterNatives(klass, methods, count) >= 0) return;
        // Any user app class with a matching name (e.g. a default-package
        // "Demo") reaches this path.  A failed RegisterNatives leaves a
        // pending NoSuchMethodError that must not escape the JVMTI callback,
        // or the class fails initialization and the app dies at startup.
        if (jni->ExceptionCheck()) jni->ExceptionClear();
        HP_ERR("RegisterNatives failed for %s — Java API unavailable for this class", class_sig);
    }
};

/// Enable JVMTI ClassPrepare events and store registrar pointer in env-local storage.
/// `ctx_ptr` is any pointer you want to retrieve in the callback.
[[nodiscard]] inline bool enable_class_prepare(jvmtiEnv* jvmti, const char* agent,
                                               void* ctx_ptr = nullptr) {
    if (!jvmti) {
        HP_ERR("%s: enable_class_prepare: null jvmtiEnv", agent);
        return false;
    }
    if (ctx_ptr) jvmti->SetEnvironmentLocalStorage(ctx_ptr);
    return enable_events(jvmti, agent, {JVMTI_EVENT_CLASS_PREPARE});
}

} // namespace hp
