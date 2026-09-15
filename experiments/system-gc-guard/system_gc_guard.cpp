/*
 * system-gc-guard — refuse explicit GC requests (`jcmd <pid> GC.run`)
 *
 * Patches SystemGCDCmd::execute(DCmdSource, JavaThread*) (vtable slot 2,
 * verified) — the diagnostic command behind `jcmd GC.run`.  The
 * replacement logs the attempt (request source: AttachAPI / MBean /
 * internal) and DROPS it, returning to the caller as if nothing happened
 * from the JVM's perspective.  The jcmd reply is empty either way.
 *
 * Why this slot: System.gc() from Java code goes through
 * java_lang_System::static_in_libraries → Runtime.gc native →
 * Universe::heap()->collect directly and never touches the dcmd — this is
 * specifically a perimeter guard against OPERATOR-triggered explicit GCs
 * via the attach/mbean surface (the classic "someone ran jcmd GC.run to
 * 'fix' memory pressure and froze the app" incident).
 *
 * The blocked-request counter is exposed through registerNatives on the
 * Demo class — the same bridge a real deployment would wire to metrics.
 *
 * Hot-path discipline: no malloc, no JVM locks, fprintf to stderr only.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🛡️ Good-karma reliability guard
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

// void SystemGCDCmd::execute(DCmdSource, JavaThread*)
using execute_fn_t = void (*)(void* self, int source, void* thread);

static jvmtiEnv*             g_jvmti = nullptr;
static hp::VtablePatch       g_patch;
static execute_fn_t          g_orig = nullptr;
static std::atomic<uint64_t> g_blocked{0};

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
    }
}

// ── replacement: log + drop, never forward ───────────────────────────────────

static void replacement_execute(void* /*self*/, int source, void* /*thread*/) {
    uint64_t seq = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
    fprintf(stderr,
            "[system-gc-guard] blocked explicit GC seq=%llu source=%s(%d)"
            " — requests via jcmd/MXBean GC.run are refused by policy\n",
            (unsigned long long)seq, source_name(source), source);
}

// ── native bridge (Demo.<natives>) ───────────────────────────────────────────

static jlong JNICALL n_blocked_requests(JNIEnv* /*env*/, jclass /*cls*/) {
    return (jlong)g_blocked.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests },
};

static void JNICALL on_class_prepare(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                     jthread /*thread*/, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
        return;
    bool match = strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

// ── JVMTI events ─────────────────────────────────────────────────────────────

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    g_patch.revert();
    HP_INFO("system-gc-guard: patch reverted on VMDeath (%llu GC requests refused)",
            (unsigned long long)g_blocked.load());
}

// ── agent ────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("system-gc-guard: no JVMTI env");
        return 1;
    }
    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath      = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_patch.apply(hp::slots::SYSTEMGC_DCMD_EXECUTE, (void*)replacement_execute)) {
        HP_ERR("system-gc-guard: vtable patch failed");
        return 1;
    }
    g_orig = (execute_fn_t)g_patch.orig_fn;
    (void)g_orig;   // policy is drop-always; original kept for revert symmetry
    HP_INFO("system-gc-guard: SystemGCDCmd::execute patched — jcmd GC.run is now a no-op");
    return 0;
}
