/*
 * system-gc-interceptor — intercept Java-level System.gc() / Runtime.gc()
 *
 * Uses Method* entry surgery (no bytecode changes, no debugger APIs): resolve
 * the two Java methods to Method*, overwrite _i2i_entry and
 * _from_interpreted_entry to point at tiny aarch64 leaf stubs, and restore on
 * VMDeath.
 *
 * The replacement stubs increment counters and return void immediately. The
 * demo runs with -Xint so interpreter dispatch always uses these entry points.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/aarch64_method_stubs.h"
#include "hotpatch/jit_memory.h"
#include "hotpatch/method_entry_patch.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>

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

static bool allocate_stubs() {
    g_stub_page = hp::alloc_jit_page(4096);
    if (!g_stub_page) return false;
    hp::jit_write_begin(g_stub_page, 4096);
    g_system_stub = hp::build_void_counter_stub((uint8_t*)g_stub_page, 0x000, &g_system_calls);
    g_runtime_stub = hp::build_void_counter_stub((uint8_t*)g_stub_page, 0x100, &g_runtime_calls);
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

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_system_patch.revert(g_offsets);
    g_runtime_patch.revert(g_offsets);
    if (g_stub_page) {
        hp::free_jit_page(g_stub_page, 4096);
        g_stub_page = nullptr;
    }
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
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return 0;
}
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
