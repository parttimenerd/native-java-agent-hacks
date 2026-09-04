/*
 * math_random_override: JVMTI agent that overrides Math.random() to return a
 * deterministic sequence, replacing it with a simple counter / configurable seed.
 *
 * Technique: JVMTI breakpoint at bytecode index 0 of Math.random() +
 * ForceEarlyReturnDouble to inject the next value from a counter.
 *
 * The agent installs a breakpoint on Math.random() once the class is loaded.
 * On every hit, ForceEarlyReturnDouble is called with the next value from an
 * atomic counter, producing the sequence 0.0, 0.001, 0.002, ... (wrapping at 1.0).
 *
 * Java API (registered via JVMTI ClassPrepare on MathRandomOverride):
 *   static native void  setSeed(long seed)   — reset the counter (seed * step)
 *   static native void  setStep(double step) — set increment per call (default: 0.001)
 *   static native long  getCallCount()       — number of calls intercepted so far
 *   static native double nextDeterministic() — peek at the next value without advancing
 *
 * Usage:
 *   -agentpath:libmath_random_override.dylib[=step]
 * Optional argument: initial step size (double). Default: 0.001
 *
 * Verified on: SapMachine 25 aarch64 macOS.
 */

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <atomic>
#include <cmath>

static jvmtiEnv* g_jvmti        = nullptr;
static jmethodID g_math_random  = nullptr;

// Deterministic state
static std::atomic<int64_t> g_call_count{0};
static std::atomic<double>  g_step{0.001};

static double next_value() {
    int64_t n = g_call_count.fetch_add(1, std::memory_order_relaxed);
    // Returns n * step, wrapping to [0, 1)
    double v = (double)(n % 1000000) * g_step.load(std::memory_order_relaxed);
    // Keep in [0, 1)
    return v - std::floor(v);
}

// ---------------------------------------------------------------------------
// Java native API
// ---------------------------------------------------------------------------
static void JNICALL java_setSeed(JNIEnv* /*jni*/, jclass /*cls*/, jlong seed) {
    g_call_count.store(seed, std::memory_order_seq_cst);
    fprintf(stderr, "math_random_override: seed set to %lld\n", (long long)seed);
}

static void JNICALL java_setStep(JNIEnv* /*jni*/, jclass /*cls*/, jdouble step) {
    g_step.store(step, std::memory_order_seq_cst);
    fprintf(stderr, "math_random_override: step set to %.6f\n", step);
}

static jlong JNICALL java_getCallCount(JNIEnv* /*jni*/, jclass /*cls*/) {
    return (jlong)g_call_count.load(std::memory_order_relaxed);
}

static jdouble JNICALL java_nextDeterministic(JNIEnv* /*jni*/, jclass /*cls*/) {
    int64_t n = g_call_count.load(std::memory_order_relaxed);
    double v = (double)(n % 1000000) * g_step.load(std::memory_order_relaxed);
    return v - std::floor(v);
}

static const JNINativeMethod kNativeMethods[] = {
    { const_cast<char*>("setSeed"),           const_cast<char*>("(J)V"),  (void*)java_setSeed          },
    { const_cast<char*>("setStep"),           const_cast<char*>("(D)V"),  (void*)java_setStep          },
    { const_cast<char*>("getCallCount"),      const_cast<char*>("()J"),   (void*)java_getCallCount     },
    { const_cast<char*>("nextDeterministic"), const_cast<char*>("()D"),   (void*)java_nextDeterministic},
};

// ---------------------------------------------------------------------------
// Install breakpoint on Math.random()
// ---------------------------------------------------------------------------
static void install_breakpoint(JNIEnv* jni) {
    jclass math_class = jni->FindClass("java/lang/Math");
    if (!math_class) {
        fprintf(stderr, "math_random_override: java/lang/Math not found\n");
        return;
    }
    g_math_random = jni->GetStaticMethodID(math_class, "random", "()D");
    if (!g_math_random) {
        fprintf(stderr, "math_random_override: Math.random() not found\n");
        jni->DeleteLocalRef(math_class);
        return;
    }
    jvmtiError err = g_jvmti->SetBreakpoint(g_math_random, 0);
    if (err != JVMTI_ERROR_NONE) {
        fprintf(stderr, "math_random_override: SetBreakpoint failed: %d\n", err);
    } else {
        fprintf(stderr, "math_random_override: breakpoint set on Math.random() bci=0\n");
    }
    jni->DeleteLocalRef(math_class);
}

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------
static void JNICALL on_breakpoint(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/,
                                  jthread thread, jmethodID method, jlocation /*loc*/) {
    if (method != g_math_random) return;
    double val = next_value();
    jvmtiError err = g_jvmti->ForceEarlyReturnDouble(thread, val);
    if (err != JVMTI_ERROR_NONE) {
        fprintf(stderr, "math_random_override: ForceEarlyReturnDouble failed: %d\n", err);
    }
}

static void JNICALL on_class_prepare(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                     jthread /*thread*/, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
        return;

    bool is_api    = strcmp(sig, "LMathRandomOverride;") == 0;
    bool is_math   = strcmp(sig, "Ljava/lang/Math;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);

    if (is_api) {
        fprintf(stderr, "math_random_override: MathRandomOverride class loaded — registering natives\n");
        jni->RegisterNatives(klass, kNativeMethods,
                             sizeof(kNativeMethods) / sizeof(kNativeMethods[0]));
    }
    if (is_math) {
        fprintf(stderr, "math_random_override: java.lang.Math loaded — installing breakpoint\n");
        install_breakpoint(jni);
    }
}

static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread /*thread*/) {
    // Math may already be loaded before VMInit; try to install the breakpoint now
    install_breakpoint(jni);
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    if (g_math_random)
        g_jvmti->ClearBreakpoint(g_math_random, 0);
    fprintf(stderr, "math_random_override: VMDeath — %lld calls intercepted\n",
            (long long)g_call_count.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        fprintf(stderr, "math_random_override: GetEnv failed\n");
        return JNI_ERR;
    }

    if (options && options[0]) {
        double step = atof(options);
        if (step > 0.0 && step < 1.0) {
            g_step.store(step, std::memory_order_relaxed);
            fprintf(stderr, "math_random_override: step=%.6f\n", step);
        }
    }

    jvmtiCapabilities caps{};
    caps.can_generate_breakpoint_events   = 1;
    caps.can_force_early_return           = 1;
    caps.can_generate_all_class_hook_events = 1;
    g_jvmti->AddCapabilities(&caps);

    jvmtiEventCallbacks cbs{};
    cbs.VMInit        = on_vm_init;
    cbs.VMDeath       = on_vm_death;
    cbs.ClassPrepare  = on_class_prepare;
    cbs.Breakpoint    = on_breakpoint;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,       nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH,      nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_BREAKPOINT,    nullptr);

    fprintf(stderr, "math_random_override: agent loaded (step=%.4f)\n",
            g_step.load());
    return JNI_OK;
}
