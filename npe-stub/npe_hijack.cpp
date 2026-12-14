/*
 * npe_hijack: JVMTI agent that intercepts NullPointerExceptions.
 *
 * Three modes (set via -DNPE_MODE=0/1/2):
 *
 *   Mode 0 — Interpreter stub swap:
 *     Overwrites TemplateInterpreter::_throw_NullPointerException_entry to point
 *     at the ArithmeticException stub instead.  Every interpreted NPE becomes
 *     "/ by zero" (ArithmeticException).
 *
 *     How it works:
 *       When the interpreter executes a bytecode that accesses a null reference,
 *       the CPU faults (SIGSEGV at address 0). The JVM signal handler catches this
 *       and, for faults in interpreter code, returns
 *       TemplateInterpreter::throw_NullPointerException_entry() as the continuation
 *       address. The interpreter resumes there — which runs the NPE throw stub.
 *       We replace this pointer with the ArithmeticException throw stub, which
 *       calls InterpreterRuntime::create_exception("java/lang/ArithmeticException",
 *       "/ by zero") and dispatches the exception.
 *
 *     Limitation: affects only interpreted NPEs (use -Xint to force interpretation,
 *     or the JIT compiled path needs separate patching via the RuntimeStub blob).
 *
 *   Mode 1 — JVMTI Exception event + in-place klass surgery:
 *     Registers for JVMTI_EVENT_EXCEPTION. When the thrown exception is a
 *     NullPointerException, the callback rewrites the narrowKlass bits in the
 *     exception object's markWord, so the same object propagates as an
 *     IllegalStateException. Works regardless of compilation tier; a catch
 *     must live in a *caller* frame to translate cleanly (see README Notes
 *     for the same-frame dispatch limit). Full mechanistic details — markWord
 *     layout, the fail-closed layout guard, and why ThrowNew cannot be used
 *     inside the callback — are documented at the mode-1 section below.
 *
 *   Mode 2 — Suppress (interpreter only, -Xint):
 *     Redirects the NPE entry to TemplateInterpreter::_remove_activation_entry,
 *     which pops the current frame and returns to the caller without any exception.
 *     The method call on a null reference simply "succeeds" with no value.
 *     WARNING: this corrupts the operand stack (the call's return value slot is
 *     undefined). Expect crashes or wrong behavior. Demo only.
 *
 * Uses hp::find_symbol from hotpatch.h for private symbol scanning.
 *
 * Verified on: SapMachine 25 aarch64 macOS.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <pthread.h>
#include <stdint.h>

#ifndef NPE_MODE
#define NPE_MODE 1
#endif

// ---------------------------------------------------------------------------
// Global state
// ---------------------------------------------------------------------------

static jvmtiEnv* g_jvmti = nullptr;
static JavaVM* g_jvm = nullptr;

#if NPE_MODE == 0 || NPE_MODE == 2
static void** g_npe_entry_slot = nullptr;
static void* g_orig_npe_entry = nullptr;
#endif

// ---------------------------------------------------------------------------
// Mode 0/2: swap the _throw_NullPointerException_entry pointer
// ---------------------------------------------------------------------------

#if NPE_MODE == 0 || NPE_MODE == 2

// TemplateInterpreter::_throw_NullPointerException_entry:
HP_MANGLE(interp_npe_entry, "__ZN19TemplateInterpreter33_throw_NullPointerException_entryE");
// TemplateInterpreter::_throw_ArithmeticException_entry:
HP_MANGLE(interp_arith_entry, "__ZN19TemplateInterpreter32_throw_ArithmeticException_entryE");
// TemplateInterpreter::_remove_activation_entry:
HP_MANGLE(interp_remove_activation_entry, "__ZN19TemplateInterpreter24_remove_activation_entryE");

static bool install_stub_swap() {
    // All three symbols are in __DATA,__common — plain writable memory.
    g_npe_entry_slot = (void**)hp::find_symbol("libjvm", interp_npe_entry);
    if (!g_npe_entry_slot) {
        fprintf(stderr, "npe_hijack: _throw_NullPointerException_entry not found\n");
        return false;
    }
    g_orig_npe_entry = *g_npe_entry_slot;
    fprintf(stderr, "npe_hijack: NPE entry slot @ %p, current code ptr = %p\n", g_npe_entry_slot,
            g_orig_npe_entry);

#if NPE_MODE == 0
    void** arith_slot = (void**)hp::find_symbol("libjvm", interp_arith_entry);
    if (!arith_slot) {
        fprintf(stderr, "npe_hijack: _throw_ArithmeticException_entry not found\n");
        return false;
    }
    fprintf(stderr, "npe_hijack: ArithmeticException entry = %p\n", *arith_slot);
    *g_npe_entry_slot = *arith_slot;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    fprintf(stderr, "npe_hijack: MODE 0 installed — interpreter NPE → ArithmeticException\n");

#else // NPE_MODE == 2
    void** remove_slot = (void**)hp::find_symbol("libjvm", interp_remove_activation_entry);
    if (!remove_slot) {
        fprintf(stderr, "npe_hijack: _remove_activation_entry not found\n");
        return false;
    }
    fprintf(stderr, "npe_hijack: remove_activation_entry = %p\n", *remove_slot);
    *g_npe_entry_slot = *remove_slot;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    fprintf(stderr,
            "npe_hijack: MODE 2 installed — interpreter NPE suppressed (DEMO: may crash!)\n");
#endif
    return true;
}

static void uninstall_stub_swap() {
    if (g_npe_entry_slot && g_orig_npe_entry) {
        *g_npe_entry_slot = g_orig_npe_entry;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        fprintf(stderr, "npe_hijack: NPE entry restored to %p\n", g_orig_npe_entry);
        g_orig_npe_entry = nullptr;
    }
}

#endif // NPE_MODE == 0 || 2

// ---------------------------------------------------------------------------
// Mode 1: JVMTI Exception event + in-place klass surgery
//
// The challenge: calling env->ThrowNew() inside the JVMTI Exception callback
// causes a JVM fatal abort. The callback fires inside an EXCEPTION_MARK scope
// in jvmtiExport.cpp::post_exception_throw(). EXCEPTION_MARK asserts no
// pending exception on scope exit — ThrowNew leaves one, triggering the assert.
//
// Solution: mutate the exception object's klass field in-place.
//
// JNI handle layout (HotSpot):
//   A local jobject has TypeTag::local = 0b00, so the jobject IS an oop* directly.
//   Dereferencing `(uintptr_t*)jobject` gives the OOP pointer (Java object address).
//   Global refs have TypeTag::global = 0b10; mask off bits[1:0] first.
//
// Java object header layout on JDK 25 with compact object headers (JEP 450,
// see markWord.hpp: klass:22 | hash:31 | unused_gap:4 | age:4 | self-fwd:1 | lock:2):
//   - Offset 0: 64-bit markWord
//   - narrow klass stored in markWord bits [63:42]  (klass_bits = 22, klass_shift = 42;
//     live: NPE markWord = 0x001ea40000000001, ISE = 0x01000c0000000001)
//   - mask = 0xFFFFFC0000000000ULL
//   - Replace: (markWord & ~mask) | (ise_klass_bits & mask)
//
// NPE and ISE share the same Throwable field layout (both extend RuntimeException),
// so swapping only the klass bits is safe: no instance size or field offset change.
// ---------------------------------------------------------------------------

#if NPE_MODE == 1

// KLASS_MASK selects the 22-bit narrowKlass field of the compact-header
// markWord (bits [63:42], klass_shift = 42 per markWord.hpp, JEP 450).
// A previous version used 0xFFFFF00000000000 (bits [63:44], shift 44), which
// silently dropped narrowKlass bits [43:42]. On builds where the NPE and ISE
// narrowKlass ids differ in those bits, the mutated oop ended up with a
// garbage klass and the JVM died with SIGSEGV in
// LinkResolver::runtime_resolve_virtual_method. It only ever worked on builds
// where both ids happened to agree in bits [43:42].
static const uint64_t KLASS_MASK = 0xFFFFFC0000000000ULL;

static jclass g_npe_class = nullptr;
static uint64_t g_npe_klass_bits = 0; // NPE narrow-klass bits (fail-closed check)
static uint64_t g_ise_klass_bits = 0; // ISE narrow-klass bits (already positioned in mask area)

// Resolve a local or global jobject to the raw OOP pointer (Java object address).
static uintptr_t oop_from_jobject(jobject ref) {
    uintptr_t ptr = (uintptr_t)ref;
    // local = 0b00: ptr is already oop*
    // global = 0b10: strip the tag bits to get oop*
    uintptr_t slot_addr = ptr & ~(uintptr_t)3;
    return *(uintptr_t*)slot_addr;
}

// Overwrite the narrow-klass field in the exception object's markWord.
static void mutate_klass_to_ise(jobject exc_obj) {
    uintptr_t oop = oop_from_jobject(exc_obj);
    if (!oop) return;

    volatile uint64_t* markword_ptr = (volatile uint64_t*)oop;
    uint64_t old_mark = *markword_ptr;
    // Fail-closed: mutate only when the object's narrowKlass bits are exactly
    // the NPE bits captured at VMInit. Any markWord layout drift turns the
    // surgery into a logged no-op (the NPE propagates untranslated) instead
    // of writing a corrupt object header (repo rule 7).
    if (!g_npe_klass_bits || (old_mark & KLASS_MASK) != g_npe_klass_bits) {
        fprintf(stderr,
                "npe_hijack: markWord layout mismatch (klass bits 0x%016llx != cached NPE "
                "0x%016llx) — refusing to mutate\n",
                (unsigned long long)(old_mark & KLASS_MASK), (unsigned long long)g_npe_klass_bits);
        return;
    }
    uint64_t new_mark = (old_mark & ~KLASS_MASK) | g_ise_klass_bits;
    fprintf(stderr, "npe_hijack: OOP=%p markword 0x%016llx → 0x%016llx\n", (void*)oop,
            (unsigned long long)old_mark, (unsigned long long)new_mark);
    *markword_ptr = new_mark;
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

static void JNICALL cb_exception(jvmtiEnv* jvmti, JNIEnv* env, jthread thread, jmethodID method,
                                 jlocation location, jobject exception, jmethodID catch_method,
                                 jlocation catch_location) {
    if (!exception || !g_npe_class || !g_ise_klass_bits) return;
    if (!env->IsInstanceOf(exception, g_npe_class)) return;

    fprintf(stderr, "npe_hijack: Mode 1 — intercepting NPE, mutating klass to ISE\n");
    mutate_klass_to_ise(exception);
}

// Create a throwaway instance of `cls` and read the narrowKlass bits out of
// its markWord. Used at VMInit both for the surgery target (ISE) and for the
// fail-closed layout baseline (exact-NPE). Returns 0 when the instance cannot
// be created — 0 klass bits disable the surgery via the cb_exception guard.
static uint64_t capture_klass_bits(JNIEnv* env, jclass cls, const char* label) {
    jmethodID init = env->GetMethodID(cls, "<init>", "()V");
    jobject obj = init ? env->NewObject(cls, init) : nullptr;
    if (!obj) {
        fprintf(stderr, "npe_hijack: cannot instantiate %s — klass bits unknown\n", label);
        return 0;
    }
    // A local jobject IS an oop* (TypeTag::local = 0b00); the OOP's first
    // 8 bytes are the markWord carrying the narrowKlass in bits [63:42].
    uintptr_t oop = *(uintptr_t*)obj;
    uint64_t markword = *(uint64_t*)oop;
    env->DeleteLocalRef(obj);
    uint64_t klass_bits = markword & KLASS_MASK;
    fprintf(stderr, "npe_hijack: %s OOP=%p markword=0x%016llx klass_bits=0x%016llx\n", label,
            (void*)oop, (unsigned long long)markword, (unsigned long long)klass_bits);
    return klass_bits;
}

#endif // NPE_MODE == 1

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------

static void JNICALL cb_vm_init(jvmtiEnv* jvmti, JNIEnv* env, jthread) {
#if NPE_MODE == 0 || NPE_MODE == 2
    install_stub_swap();
    // debug: re-read the slot to confirm our write is visible after VMInit
    if (g_npe_entry_slot) {
        fprintf(stderr, "npe_hijack: post-VMInit readback: *slot = %p\n", *g_npe_entry_slot);
    }
#endif

#if NPE_MODE == 1
    // Enable the Exception event and capture both classes' klass bits: ISE is
    // the surgery target, exact-NPE is the baseline for the fail-closed
    // layout guard in mutate_klass_to_ise.
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_EXCEPTION, nullptr);
    fprintf(stderr, "npe_hijack: Mode 1 — JVMTI Exception event enabled\n");

    jclass npe_local = env->FindClass("java/lang/NullPointerException");
    if (npe_local) {
        g_npe_class = (jclass)env->NewGlobalRef(npe_local); // IsInstanceOf handle for cb_exception
        g_npe_klass_bits = capture_klass_bits(env, npe_local, "NPE");
        env->DeleteLocalRef(npe_local);
    }

    jclass ise_local = env->FindClass("java/lang/IllegalStateException");
    if (ise_local) {
        g_ise_klass_bits = capture_klass_bits(env, ise_local, "ISE");
        env->DeleteLocalRef(ise_local);
    }

    fprintf(stderr, "npe_hijack: cached NPE=%p ise_klass_bits=0x%016llx\n", g_npe_class,
            (unsigned long long)g_ise_klass_bits);
    if (!g_npe_klass_bits || !g_ise_klass_bits) {
        fprintf(stderr, "npe_hijack: mode 1 disengaged — the markWord carries no klass bits. "
                        "Run with -XX:+UseCompactObjectHeaders (default on JDK 26+).\n");
    }
#endif
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
#if NPE_MODE == 0 || NPE_MODE == 2
    uninstall_stub_swap();
#endif
}

// ---------------------------------------------------------------------------
// Agent entry points
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    fprintf(stderr, "npe_hijack: Agent_OnLoad (pid=%d, mode=%d)\n", (int)getpid(), NPE_MODE);
    g_jvm = vm;

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        fprintf(stderr, "npe_hijack: GetEnv failed\n");
        return JNI_ERR;
    }

    // Mode 1 needs can_generate_exception_events before the Exception event can
    // be enabled. It uses raw JVMTI calls with manual error logging — a
    // documented exception to repo rule 10 (checked wrappers), because the raw
    // error codes are part of this agent's demo output.
#if NPE_MODE == 1
    {
        jvmtiCapabilities caps = {};
        caps.can_generate_exception_events = 1;
        jvmtiError err = g_jvmti->AddCapabilities(&caps);
        fprintf(stderr, "npe_hijack: AddCapabilities(exception_events) = %d\n", err);
    }
#endif

    jvmtiEventCallbacks cbs = {};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
#if NPE_MODE == 1
    cbs.Exception = cb_exception;
#endif
    jvmtiError err_cb = g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    fprintf(stderr, "npe_hijack: SetEventCallbacks = %d\n", err_cb);

    if (!hp::enable_events(g_jvmti, "npe_hijack", {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;
#if NPE_MODE == 1
    {
        jvmtiError err =
            g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_EXCEPTION, nullptr);
        fprintf(stderr, "npe_hijack: SetEventNotificationMode(EXCEPTION) = %d\n", err);
    }
#endif

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
#if NPE_MODE == 0 || NPE_MODE == 2
    uninstall_stub_swap();
#endif
}
