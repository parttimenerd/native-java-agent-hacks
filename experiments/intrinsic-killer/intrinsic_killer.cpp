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
 * methods in peak (C2) code.  Results stay within the java.lang.Math
 * contract: sqrt/tan/log/pow/exp/cbrt are bit-identical with and without
 * the veto (measured), while the aarch64 C2 sin/cos stubs may differ from
 * the portable fdlibm bodies by 1 ulp (spec-allowed; StrictMath is the
 * bit-exact baseline and is unaffected).  Only speed is meant to differ.
 *
 * Useful angle:  measure how much of your benchmark's speed comes from
 *                intrinsics rather than from C2's own optimisation quality;
 *                compare interpreter/C1 vs C2 intrinsic coverage; "worst
 *                case" performance floor for JDK upgrades.
 *
 * Note: to kill only SOME methods, decode the methodHandle and decide per
 * method.  Here we indiscriminately nuke everything for the demo.
 *
 * A class named `Demo` gets the native `deniedIntrinsics()` (veto counter).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux.
 * Category: 🤔 Research / perf forensics
 */

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

#include "../../hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

using is_intrinsic_fn_t = bool (*)(void* self, const void* methodHandle);

static hp::AgentContext g_ctx("intrinsic-killer");
static std::atomic<uint64_t> g_denied{0};

// ── replacement ──────────────────────────────────────────────────────────────

// Runs on a C2 CompilerThread (no safepoint, no JVM lock held). The original
// is never consulted: we veto unconditionally. To be surgical, keep the
// original from patch_vtable(...).orig, decode the methodHandle here (klass +
// name via gHotSpotVMStructs offsets) and forward for methods you keep.
static bool replacement_is_intrinsic_supported(void* /*self*/, const void* /*method*/) {
    uint64_t n = g_denied.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 10 || (n % 1000) == 0) {
        HP_INFO("intrinsic-killer: denied intrinsic #%lu — C2 will compile the plain Java body",
                (unsigned long)n);
    }
    return false; // "no intrinsic available"
}

// ── JNI bridge ───────────────────────────────────────────────────────────────

static jlong JNICALL n_denied_count(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_denied.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("deniedIntrinsics"), const_cast<char*>("()J"), (void*)n_denied_count},
};

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread /*thread*/,
                                     jclass klass) {
    char* sig = nullptr;
    if (jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = strcmp(sig, "LDemo;") == 0;
    jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;

    // Any user app class named "Demo" (default package) triggers this path:
    // if it doesn't declare our native, RegisterNatives throws — the pending
    // exception must not escape the JVMTI callback or the class fails to init.
    jint rc = jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
    if (rc != JNI_OK) {
        if (jni->ExceptionCheck()) jni->ExceptionClear();
        HP_ERR("intrinsic-killer: RegisterNatives on Demo failed (rc=%d) — class does not "
               "declare deniedIntrinsics; Java API unavailable",
               (int)rc);
    }
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    g_ctx.shutdown();
    HP_INFO("intrinsic-killer: patch reverted on VMDeath (%lu intrinsics denied total)",
            (unsigned long)g_denied.load());
}

// ── agent ────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("intrinsic-killer: GetEnv failed");
        return JNI_ERR;
    }

    g_ctx.patch_vtable<is_intrinsic_fn_t>(C2COMPILER_IS_INTRINSIC_SUPPORTED,
                                          replacement_is_intrinsic_supported);
    if (!g_ctx.ok()) {
        HP_ERR("intrinsic-killer: C2Compiler::is_intrinsic_supported patch failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    if (!hp::setup_events(jvmti, "intrinsic-killer", cbs,
                          {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;
    HP_INFO("intrinsic-killer: C2Compiler::is_intrinsic_supported patched — all C2 intrinsics "
            "vetoed");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
