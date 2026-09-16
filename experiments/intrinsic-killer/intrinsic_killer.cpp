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

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

#include "hotpatch/hotpatch.h"
#include "slots.h"

using is_intrinsic_fn_t = bool (*)(void* self, const void* methodHandle);

static hp::AgentContext       g_ctx;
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

// ── agent ────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    jint rc = g_ctx.init(vm, options, "intrinsic-killer")
        .patch<is_intrinsic_fn_t>(hp::slots::C2COMPILER_IS_INTRINSIC_SUPPORTED,
                                   replacement_is_intrinsic_supported)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("intrinsic-killer: patch reverted on VMDeath (%lu intrinsics denied total)",
                    (unsigned long)g_denied.load());
        })
        .commit();
    if (rc == JNI_OK) g_orig = (is_intrinsic_fn_t)g_ctx.patches_[0].orig_fn;
    return rc;
}
