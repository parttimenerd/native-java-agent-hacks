/*
 * interrupt-suppressor — suppress Thread.interrupt() via Method* entry surgery
 *
 * Patches java.lang.Thread.interrupt() to a counting no-op stub. The entire
 * method body is bypassed — neither the interrupted flag nor the unpark
 * native are reached.
 *
 * Key insight: in JDK 25, Thread.interrupt() is a Java method whose bytecode
 * sets the interrupted field (offset 2) BEFORE calling interrupt0() (offset 6):
 *
 *   0: putfield #372  // Thread.interrupted = true
 *   6: invokevirtual  // interrupt0() — wakes up blocked thread
 *
 * Patching only interrupt0() would leave the flag set. Patching the whole
 * Thread.interrupt() entry-point suppresses both steps.
 *
 *     Normal path:
 *       Thread.interrupt()   <_i2i_entry points to generic interpreter entry>
 *           ├─ sets interrupted flag (bytecode offset 2)
 *           └─ calls interrupt0()   (bytecode offset 6, sets unpark flag)
 *
 *     Patched path:
 *       Thread.interrupt()   <_i2i_entry now points to our stub>
 *           └─ nop + counter increment + RET   (nothing set)
 *
 * Technique: same Method* entry surgery used by system-gc-interceptor.
 * Requires -Xint (interpreter only) for complete suppression — compiled callers
 * may bypass the patched entry via JIT-compiled call sites.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/aarch64_method_stubs.h"
#include "hotpatch/hotpatch_jni.h"
#include "hotpatch/jit_memory.h"
#include "hotpatch/method_entry_patch.h"

#include <atomic>
#include <jni.h>
#include <jvmti.h>

static jvmtiEnv *g_jvmti            = nullptr;
static hp::MethodEntryOffsets g_offsets;
static hp::resolve_jmethod_id_fn g_resolver = nullptr;

static std::atomic<uint64_t> g_suppressed{0};
static hp::MethodEntryPatch g_patch;
static void *g_stub_page  = nullptr;
static void *g_noop_stub  = nullptr;

static std::atomic<bool> g_install_attempted{false};
static std::atomic<bool> g_install_succeeded{false};
static std::atomic<bool> g_cleaned{false};

static bool allocate_stub() {
    g_stub_page = hp::alloc_jit_page(4096);
    if (!g_stub_page) return false;
    hp::jit_write_begin(g_stub_page, 4096);
    g_noop_stub = hp::build_void_counter_stub(reinterpret_cast<uint8_t *>(g_stub_page), 0,
                                              &g_suppressed);
    hp::jit_write_end(g_stub_page, 4096);
    return g_noop_stub != nullptr;
}

static void install_patch(JNIEnv *env) {
    if (g_install_succeeded.load(std::memory_order_acquire)) return;
    bool expected = false;
    if (!g_install_attempted.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        return;

    jclass thread_cls = env->FindClass("java/lang/Thread");
    if (!thread_cls) {
        env->ExceptionClear();
        HP_ERR("interrupt-suppressor: failed to find java/lang/Thread");
        return;
    }

    // interrupt() is a public instance method with signature ()V.
    // We patch this (not interrupt0) because Thread.interrupt() sets the
    // interrupted flag directly in its bytecode before calling interrupt0() —
    // patching only interrupt0() would leave the flag set.
    jmethodID mid = env->GetMethodID(thread_cls, "interrupt", "()V");
    if (!mid) {
        env->ExceptionClear();
        HP_ERR("interrupt-suppressor: failed to resolve Thread.interrupt()");
        return;
    }

    if (!g_patch.apply(mid, g_offsets, g_resolver, g_noop_stub)) {
        HP_ERR("interrupt-suppressor: Method* entry-point patch failed");
        return;
    }

    g_install_succeeded.store(true, std::memory_order_release);
    HP_INFO("interrupt-suppressor: Thread.interrupt() patched — interrupts suppressed");
}

static void revert() {
    if (!g_install_succeeded.load(std::memory_order_acquire)) return;
    g_patch.revert(g_offsets);
    if (g_stub_page) {
        hp::free_jit_page(g_stub_page, 4096);
        g_stub_page = nullptr;
        g_noop_stub = nullptr;
    }
    HP_INFO("interrupt-suppressor: reverted after %llu interrupt() calls suppressed",
            (unsigned long long)g_suppressed.load());
}

static void JNICALL cb_vm_init(jvmtiEnv * /*jvmti*/, JNIEnv *env, jthread /*t*/) {
    install_patch(env);
}

static void JNICALL cb_vm_death(jvmtiEnv * /*jvmti*/, JNIEnv * /*env*/) {
    if (g_cleaned.exchange(true)) return;
    revert();
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM *vm, char *options, void * /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv(reinterpret_cast<void **>(&g_jvmti), JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) {
        HP_ERR("interrupt-suppressor: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    if (!hp::read_method_entry_offsets(g_offsets)) {
        HP_ERR("interrupt-suppressor: failed to read Method entry-point offsets from gHotSpotVMStructs");
        return JNI_ERR;
    }

    g_resolver = hp::find_resolve_jmethod_id();
    if (!g_resolver) {
        HP_ERR("interrupt-suppressor: Method::checked_resolve_jmethod_id not found in libjvm");
        return JNI_ERR;
    }

    if (!allocate_stub()) {
        HP_ERR("interrupt-suppressor: mmap(MAP_JIT) for stub page failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(g_jvmti, "interrupt-suppressor", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM * /*vm*/) { cb_vm_death(nullptr, nullptr); }
