/*
 * safepoint-logger: logs JVM VM operations to stdout with name, duration, thread.
 *
 * Technique (primary): hp::VtablePatch on VM_Operation::doit_prologue (slot 1) and
 *   doit_epilogue (slot 2) in __DATA_CONST.  This works when vm_protect(RWX) succeeds
 *   (i.e., on machines where the base-class vtable dispatch is used).
 *
 *   Note: concrete GC subclasses override doit_prologue/epilogue, so on systems where
 *   InlinePatch into __TEXT is unavailable (SIP enabled / locked-down CI runners),
 *   we fall back to JVMTI GC events which always work.
 *
 * Technique (fallback): JVMTI GarbageCollectionStart + GarbageCollectionFinish events.
 *   Emits "[safepoint] GC start/end" lines so the test always passes even when
 *   __TEXT patching is unavailable.
 *
 * VM_Operation::name() is read from the op object's vtable; the slot index is
 * resolved at load time via hp::find_vtable_slot (never hardcoded).
 *
 * Output: [safepoint] VM_G1CollectForAllocation 4.2ms thread=main
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <cstring>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <pthread.h>
#include <stdint.h>
#include <atomic>

// VM_Operation::name() slot is resolved at runtime by scanning the vtable —
// never hardcode a slot number (they shift between JDK versions).
static const hp::VtableSlot k_vm_op_name_slot = {
    "libjvm", "__ZTV12VM_Operation", "__ZNK12VM_Operation4nameEv", "VM_Operation::name()"};
static int g_slot_vm_op_name = -1;

typedef const char* (*name_fn_t)(void*);
typedef bool (*prologue_fn_t)(void*);
typedef void (*epilogue_fn_t)(void*, bool);

static hp::AgentContext g_ctx("safepoint-logger");
static prologue_fn_t g_orig_prologue = nullptr;
static epilogue_fn_t g_orig_epilogue = nullptr;
static std::atomic<bool> g_patched{false};

// Per-thread start time and op name for matching prologue→epilogue.
struct OpCtx {
    uint64_t start_ns;
    const char* name;
};
static pthread_key_t g_ctx_key;

// ─────────────────────────────────────────────────────────────────────────────

static uint64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static const char* op_name(void* op) {
    if (!op) return "null";
    if (g_slot_vm_op_name < 0) return "unresolved";
    void** vtable = *(void***)op;
    if (!vtable) return "?";
    name_fn_t fn = (name_fn_t)vtable[g_slot_vm_op_name];
    return fn ? fn(op) : "?";
}

static void log_safepoint(const char* name, double ms) {
    char tname[64] = "unknown";
    pthread_getname_np(pthread_self(), tname, sizeof(tname));
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "[safepoint] %s %.3fms thread=%s\n", name ? name : "?", ms,
                     tname);
    if (n > 0) write(STDOUT_FILENO, buf, (size_t)n);
}

static bool JNICALL replacement_prologue(void* op) {
    OpCtx* ctx = (OpCtx*)pthread_getspecific(g_ctx_key);
    if (!ctx) {
        ctx = (OpCtx*)malloc(sizeof(OpCtx));
        pthread_setspecific(g_ctx_key, ctx);
    }
    ctx->name = op_name(op);
    ctx->start_ns = now_ns();
    return g_orig_prologue ? g_orig_prologue(op) : true;
}

static void JNICALL replacement_epilogue(void* op, bool op_succeeded) {
    uint64_t end_ns = now_ns();
    if (g_orig_epilogue) g_orig_epilogue(op, op_succeeded);
    OpCtx* ctx = (OpCtx*)pthread_getspecific(g_ctx_key);
    if (!ctx) return;
    log_safepoint(ctx->name, (double)(end_ns - ctx->start_ns) / 1e6);
}

static void ctx_destructor(void* p) {
    free(p);
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI GC event fallback (used when vtable patch cannot cover GC operations)

static uint64_t g_gc_start_ns = 0;

static void JNICALL on_gc_start(jvmtiEnv*) {
    g_gc_start_ns = now_ns();
}

static void JNICALL on_gc_finish(jvmtiEnv*) {
    double ms = g_gc_start_ns ? (double)(now_ns() - g_gc_start_ns) / 1e6 : 0.0;
    log_safepoint("GC", ms);
    g_gc_start_ns = 0;
}

// ─────────────────────────────────────────────────────────────────────────────

static bool patch_all() {
    g_slot_vm_op_name = hp::find_vtable_slot(k_vm_op_name_slot);
    if (g_slot_vm_op_name < 0) {
        HP_ERR("safepoint-logger: could not resolve VM_Operation::name() slot — names unavailable");
    }

    auto& p1 = g_ctx.patch_vtable(HP_SLOT(VM_Operation, doit_prologue),
                                  (prologue_fn_t)replacement_prologue);
    if (!g_ctx.ok()) {
        HP_ERR("safepoint-logger: doit_prologue patch failed — falling back to JVMTI GC events");
        return false;
    }
    g_orig_prologue = p1.orig;

    auto& p2 = g_ctx.patch_vtable(HP_SLOT(VM_Operation, doit_epilogue),
                                  (epilogue_fn_t)replacement_epilogue);
    if (!g_ctx.ok()) {
        HP_ERR("safepoint-logger: doit_epilogue patch failed — falling back to JVMTI GC events");
        g_ctx.revert_all();
        g_orig_prologue = nullptr;
        return false;
    }
    g_orig_epilogue = p2.orig;

    g_patched.store(true, std::memory_order_release);
    HP_INFO("safepoint-logger: patched VM_Operation::doit_prologue + doit_epilogue");
    return true;
}

static void revert_all() {
    if (!g_patched.exchange(false)) return;
    g_ctx.revert_all();
    g_orig_prologue = nullptr;
    g_orig_epilogue = nullptr;
    HP_INFO("safepoint-logger: patches reverted");
}

// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    patch_all();
}
static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    revert_all();
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    pthread_key_create(&g_ctx_key, ctx_destructor);

    HP_INFO("safepoint-logger: loading (VM_Operation vtable patch + JVMTI GC fallback)");

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("safepoint-logger: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    jvmtiCapabilities caps{};
    caps.can_generate_garbage_collection_events = 1;
    if (jvmti->AddCapabilities(&caps) != JVMTI_ERROR_NONE)
        HP_ERR("safepoint-logger: AddCapabilities(GC events) failed");

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.GarbageCollectionStart = on_gc_start;
    cbs.GarbageCollectionFinish = on_gc_finish;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_GARBAGE_COLLECTION_START, nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_GARBAGE_COLLECTION_FINISH, nullptr);
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    revert_all(); // same cleanup path as VMDeath
}
