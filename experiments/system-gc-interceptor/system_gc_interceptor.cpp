/*
 * system-gc-interceptor — intercept Java-level System.gc() / Runtime.gc()
 *
 * Uses Method* entry surgery (no bytecode changes, no debugger APIs): resolve
 * the two Java methods to Method*, overwrite _i2i_entry and
 * _from_interpreted_entry to point at tiny hand-assembled leaf stubs (aarch64
 * or x86_64), and restore both entries on VMDeath / Agent_OnUnload.
 *
 * The replacement stubs atomically increment a per-method counter and return
 * void immediately — no GC is ever requested. Run with -Xint: JIT-compiled
 * callers would bypass the patched interpreter entries.
 *
 * Patches are installed from VMInit (or the first ClassPrepare of System /
 * Runtime, whichever comes first) so JNI is fully usable. A class named `Demo`
 * gets two natives (systemGcCalls / runtimeGcCalls) to read the counters.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "hotpatch/method_stubs.h"
#include "hotpatch/jit_memory.h"
#include "hotpatch/method_entry_patch.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <cstring>

static jvmtiEnv* g_jvmti = nullptr;
static hp::MethodEntryOffsets g_offsets;
static hp::resolve_jmethod_id_fn g_resolver = nullptr;

static std::atomic<uint64_t> g_system_calls{0};
static std::atomic<uint64_t> g_runtime_calls{0};

static hp::MethodEntryPatch g_system_patch;
static hp::MethodEntryPatch g_runtime_patch;

static void* g_stub_page = nullptr;
static void* g_system_stub = nullptr;
static void* g_runtime_stub = nullptr;
static std::atomic<bool> g_install_attempted{false};
static std::atomic<bool> g_install_succeeded{false};

// Like hp::build_void_counter_stub but on aarch64 uses an EXCLUSIVE (ldxr/stxr)
// RMW loop: the shared helper's plain ldr/add/str loses increments under
// multi-thread -Xint storm (observed: ~80k/200k, 16 threads). On x86_64,
// LOCK INC in the shared helper already provides the same guarantee.
static void* build_void_counter_stub_atomic(uint8_t* page, size_t code_off,
                                            std::atomic<uint64_t>* counter) {
#ifdef __aarch64__
    auto emit = [](uint32_t** p, uint32_t insn) { *(*p)++ = insn; };
    auto ldr_x10_lit = [](int offset_words) {
        return 0x58000000u | ((uint32_t)(offset_words & 0x7ffff) << 5) | 10u;
    };
    constexpr uint32_t kLdxrX9FromX10 = 0xC85F7D49u; // LDXR X9, [X10]
    constexpr uint32_t kAddX9One = 0x91000529u;      // ADD X9, X9, #1
    constexpr uint32_t kStxrW11X9X10 = 0xC80B7D49u;  // STXR W11, X9, [X10]
    constexpr uint32_t kCbnzW11Back3 = 0x35FFFFABu;  // CBNZ W11, -12 (retry)
    constexpr uint32_t kMovSpFromX19 = 0x9100027Fu;  // ADD SP, X19, #0
    constexpr uint32_t kRet = 0xD65F03C0u;           // RET
    constexpr uint32_t kNop = 0xD503201Fu;

    uint32_t* p = reinterpret_cast<uint32_t*>(page + code_off);
    uint64_t* literal = reinterpret_cast<uint64_t*>(page + code_off + 0x40);
    *literal = reinterpret_cast<uint64_t>(counter);

    int words =
        static_cast<int>((reinterpret_cast<uint8_t*>(literal) - reinterpret_cast<uint8_t*>(p)) / 4);
    emit(&p, ldr_x10_lit(words));
    emit(&p, kLdxrX9FromX10);
    emit(&p, kAddX9One);
    emit(&p, kStxrW11X9X10);
    emit(&p, kCbnzW11Back3);
    emit(&p, kMovSpFromX19);
    emit(&p, kRet);
    while ((reinterpret_cast<uintptr_t>(p) & 0x7u) != 0)
        emit(&p, kNop);
    return page + code_off;
#else
    // On other arches, the shared hp::build_void_counter_stub is sufficient.
    return hp::build_void_counter_stub(page, code_off, counter);
#endif
}

static bool allocate_stubs() {
    g_stub_page = hp::alloc_jit_page(4096);
    if (!g_stub_page) return false;
    hp::jit_write_begin(g_stub_page, 4096);
    g_system_stub = build_void_counter_stub_atomic((uint8_t*)g_stub_page, 0x000, &g_system_calls);
    g_runtime_stub = build_void_counter_stub_atomic((uint8_t*)g_stub_page, 0x100, &g_runtime_calls);
    hp::jit_write_end(g_stub_page, 4096);
    return true;
}

static void install_patches(JNIEnv* jni) {
    if (g_install_succeeded.load(std::memory_order_acquire)) return;
    bool expected = false;
    if (!g_install_attempted.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        return;

    jclass system_cls = jni->FindClass("java/lang/System");
    if (!system_cls) {
        jni->ExceptionClear();
        HP_ERR("system-gc-interceptor: failed to find java/lang/System");
        return;
    }
    jclass runtime_cls = jni->FindClass("java/lang/Runtime");
    if (!runtime_cls) {
        jni->ExceptionClear();
        HP_ERR("system-gc-interceptor: failed to find java/lang/Runtime");
        return;
    }

    jmethodID system_gc = jni->GetStaticMethodID(system_cls, "gc", "()V");
    if (!system_gc) {
        jni->ExceptionClear();
        HP_ERR("system-gc-interceptor: failed to resolve System.gc");
        return;
    }
    jmethodID runtime_gc = jni->GetMethodID(runtime_cls, "gc", "()V");
    if (!runtime_gc) {
        jni->ExceptionClear();
        HP_ERR("system-gc-interceptor: failed to resolve Runtime.gc");
        return;
    }

    if (!g_system_patch.apply(system_gc, g_offsets, g_resolver, g_system_stub) ||
        !g_runtime_patch.apply(runtime_gc, g_offsets, g_resolver, g_runtime_stub)) {
        g_system_patch.revert(g_offsets);
        g_runtime_patch.revert(g_offsets);
        HP_ERR("system-gc-interceptor: failed to apply Method* patches");
        return;
    }

    g_install_succeeded.store(true, std::memory_order_release);
    HP_INFO("system-gc-interceptor: patched java/lang/System.gc and java/lang/Runtime.gc");
}

static jlong JNICALL n_system_gc_calls(JNIEnv*, jclass) {
    return (jlong)g_system_calls.load(std::memory_order_relaxed);
}

static jlong JNICALL n_runtime_gc_calls(JNIEnv*, jclass) {
    return (jlong)g_runtime_calls.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("systemGcCalls"), const_cast<char*>("()J"), (void*)n_system_gc_calls},
    {const_cast<char*>("runtimeGcCalls"), const_cast<char*>("()J"), (void*)n_runtime_gc_calls},
};

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    bool system = std::strcmp(sig, "Ljava/lang/System;") == 0;
    bool runtime = std::strcmp(sig, "Ljava/lang/Runtime;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (system || runtime) {
        install_patches(jni);
    }
    if (match) {
        jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
    }
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv* jni, jthread) {
    install_patches(jni);
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_system_patch.revert(g_offsets);
    g_runtime_patch.revert(g_offsets);
    // Deliberately NOT munmap'ing the stub page: daemon threads can still be
    // executing Java code while VMDeath is delivered, and a daemon that
    // branched into the stub just before the entry revert would fault with
    // SEGV_ACCERR in the freed page (reproduced: SgiExitStormT1, 13/64 exit-
    // storm runs). The kernel reclaims the 4 KB at process exit; the patched
    // Method* entries themselves are restored above, so the JVM is unmodified.
    HP_INFO("system-gc-interceptor: reverted patches on VMDeath (system=%llu runtime=%llu)",
            (unsigned long long)g_system_calls.load(), (unsigned long long)g_runtime_calls.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("system-gc-interceptor: no JVMTI env");
        return 1;
    }
    if (!hp::read_method_entry_offsets(g_offsets)) return 1;
    g_resolver = hp::find_resolve_jmethod_id();
    if (!g_resolver) {
        HP_ERR("system-gc-interceptor: Method::checked_resolve_jmethod_id not found");
        return 1;
    }
    if (!allocate_stubs()) return 1;

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    if (!hp::setup_events(g_jvmti, "system-gc-interceptor", cbs,
                          {JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return 1;
    return 0;
}
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
