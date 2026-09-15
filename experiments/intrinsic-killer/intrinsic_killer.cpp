/*
 * intrinsic-killer — selectively disable C2 JIT intrinsics via vtable patch
 *
 * Patches C2Compiler::is_intrinsic_supported(methodHandle) — the SINGLE
 * choke point at which C2 asks "do I have a hand-written assembly fast
 * path for this Java method?".  Making it return false kills ALL C2
 * intrinsics process-wide: Math.sqrt/log/sin/pow, System.arraycopy,
 * Object.hashCode, CRC32/CRC32C, String.compareTo/intrinsics, memcpy
 * patterns, Unsafe, ...  C2 compiles the plain Java body instead.
 *
 * The interpreter and C1 still use their own intrinsic fast paths, so the
 * process keeps running correctly — it just never accelerates intrinsified
 * methods in peak (C2) code.  Everything stays semantically identical:
 * Math.sqrt and StrictMath.sqrt produce bit-identical results; only speed
 * differs.
 *
 * Useful angle:  measure how much of your benchmark's speed comes from
 *                intrinsics rather than from C2's own optimisation quality;
 *                compare interpreter/C1 vs C2 intrinsic coverage; "worst
 *                case" performance floor for JDK upgrades.
 *
 * Note: to kill only SOME methods, decode the methodHandle and decide per
 * method.  Here we indiscriminately nuke everything for the demo.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🤔 Research / perf forensics
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

using is_intrinsic_fn_t = bool (*)(void* self, const void* methodHandle);

static jvmtiEnv*              g_jvmti = nullptr;
static hp::VtablePatch        g_patch;
static is_intrinsic_fn_t      g_orig  = nullptr;
static std::atomic<uint64_t>  g_denied{0};

// ── replacement ──────────────────────────────────────────────────────────────

static bool replacement_is_intrinsic_supported(void* self, const void* method) {
    // No veto filter: deny everything.  To be surgical, compare the
    // methodHandle here (klass mirror + name via gHotSpotVMStructs offsets).
    uint64_t n = g_denied.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 10 || (n % 1000) == 0) {
        HP_INFO("intrinsic-killer: denied intrinsic #%lu — C2 will compile the plain Java body",
                (unsigned long)n);
    }
    (void)g_orig;  // never consulted — we veto unconditionally
    (void)self; (void)method;
    return false;  // "no intrinsic available"
}

// ── JNI bridge ───────────────────────────────────────────────────────────────

static jlong JNICALL n_denied_count(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_denied.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("deniedIntrinsics"), const_cast<char*>("()J"), (void*)n_denied_count },
};

// ── JVMTI events ─────────────────────────────────────────────────────────────

static void JNICALL on_class_prepare(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                     jthread /*thread*/, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
        return;
    bool match = strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (match)
        jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    g_patch.revert();
    HP_INFO("intrinsic-killer: patch reverted on VMDeath (%lu intrinsics denied total)",
            (unsigned long)g_denied.load());
}

// ── agent ────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("intrinsic-killer: no JVMTI env");
        return 1;
    }
    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath      = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_patch.apply(hp::slots::C2COMPILER_IS_INTRINSIC_SUPPORTED,
                       (void*)replacement_is_intrinsic_supported)) {
        HP_ERR("intrinsic-killer: vtable patch failed");
        return 1;
    }
    g_orig = (is_intrinsic_fn_t)g_patch.orig_fn;
    HP_INFO("intrinsic-killer: C2Compiler::is_intrinsic_supported patched — all C2 intrinsics vetoed");
    return 0;
}