/*
 * safepoint-logger: log every HotSpot VM operation (the work the VM thread
 * runs, usually at a safepoint) with its name, wall-clock duration and
 * thread, and print a per-operation summary at VM exit.
 *
 *   stdout: [safepoint] G1CollectFull 0.761ms thread=VM Thread
 *   stderr at exit:
 *     [safepoint-summary] per-op wall-clock pauses (count, total, max):
 *     [safepoint-summary] G1CollectFull      count=460 total=1531.588ms max=4.726ms
 *
 * Technique — hp::VtablePatch on doit_prologue / doit_epilogue of CONCRETE
 * VM operation vtables (G1, Serial, Parallel, ZGC phases, thread/heap dumps):
 *   - Patching the abstract VM_Operation vtable would be inert: dispatch goes
 *     through the concrete subclass's own vtable copy of the slot.
 *   - Collection ops inherit the hooks from VM_GC_Operation, the others from
 *     VM_Operation; which one applies is probed per class at load time.
 *   - The hooks run in different families, so the replacement looks up the
 *     right original through a reverse map vtable → originals (g_op_hooks).
 *   - prologue records the start time and op name in thread-local storage,
 *     epilogue computes the duration; both run on the requesting thread.
 *   - VM_Operation::name() is called through the op's own vtable; its slot
 *     is found with hp::find_vtable_slot (never hard-coded).
 *
 * Additionally, JVMTI GarbageCollectionStart/Finish events always log an
 * unnamed "[safepoint] GC <ms>" line — the only output if no vtable could be
 * patched (unknown JVM build), and a second, unnamed line per GC otherwise.
 *
 * Hot-path rules (AGENTS.md rule 8): the hooks use clock_gettime, snprintf
 * into stack buffers, write(2), atomics and a fixed table — no malloc, no JVM
 * calls. All patches are reverted at VMDeath and in Agent_OnUnload.
 *
 * Options: quiet / verbose (log level of the agent's own messages).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

// VM_Operation::name() slot is resolved at runtime by scanning the vtable —
// never hardcode a slot number (they shift between JDK versions).
static int g_slot_vm_op_name = -1;

typedef const char* (*name_fn_t)(void*);
typedef bool (*prologue_fn_t)(void*);
typedef void (*epilogue_fn_t)(void*, bool);

static hp::AgentContext g_ctx("safepoint-logger");
static std::atomic<bool> g_patched{false};

// Reverse map: concrete op vtable → the original hooks that table held. The
// implementations differ per op family (VM_GC_Operation overrides the hooks
// of plain VM_Operation), so the replacement cannot share one global
// original — it must look up the right one by the op's vtable.
struct OpVtableHooks {
    void** vtable;
    prologue_fn_t orig_prologue;
    epilogue_fn_t orig_epilogue;
};
// Entries are published (release) BEFORE their slots are patched and never
// removed, so a hook can always find its originals — also for an op that
// entered the hook just before the VMDeath revert.
static OpVtableHooks g_op_hooks[48];
static std::atomic<size_t> g_op_hooks_n{0};

static const OpVtableHooks* find_hooks(void* op) {
    void** vt = op ? *(void***)op : nullptr;
    if (!vt) return nullptr;
    const size_t n = g_op_hooks_n.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; i++) {
        if (g_op_hooks[i].vtable == vt) return &g_op_hooks[i];
    }
    return nullptr;
}

// Per-thread start time and op name for matching prologue→epilogue.
// thread_local storage, NOT malloc'd TLS from pthread_setspecific: the
// prologue hook runs inside doit_prologue on the requesting thread (JVM locks held —
// Heap_lock for GC ops), where malloc is a rule-8 violation. A thread_local
// POD is allocated by the TLS machinery outside our control and the access
// itself is just a base-pointer load.
struct OpCtx {
    uint64_t start_ns;
    const char* name;
};
static thread_local OpCtx t_ctx;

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
    // OS-level thread name: async-signal-safe, no JVM call (rule 8). Linux caps
    // it at 15 chars, so "Signal Dispatcher" is logged as "Signal Dispatch".
    char tname[64] = "";
    pthread_getname_np(pthread_self(), tname, sizeof(tname));
    if (!tname[0]) snprintf(tname, sizeof(tname), "(unnamed)"); // e.g. the launcher's main thread
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "[safepoint] %s %.3fms thread=%s\n", name ? name : "?", ms,
                     tname);
    if (n > 0) {
        ssize_t r = write(STDOUT_FILENO, buf, (size_t)n);
        (void)r;
    }
}

// ── Per-op-name wall-clock dashboard ─────────────────────────────────────────
// Aggregates count / total / max pause time per VM-op name across the whole
// run, printed as a summary table at VMDeath. Buckets are keyed by the
// `const char*` that VM_Operation::name() returns: on HotSpot those point into
// the static VM_Operation::_names[] table, so the pointer is stable for the
// life of the process and identity (==) is a valid key. The bucket is claimed
// exactly once per distinct pointer via an atomic CAS; the name text is copied
// a single time at claim so we never dereference a name pointer twice.
//
// The epilogue hook runs on the requesting thread (not necessarily the
// VMThread) with no JVM lock held that we rely on, but we still keep this
// strictly rule-8-clean: fixed table, atomics, no malloc, no JVM calls. A
// 64-way table is far more than the ~30 op classes we can hook, so overflow
// only degrades to "unbucketed" — never corrupts.
struct OpBucket {
    std::atomic<const char*> key{nullptr}; // stable name pointer; nullptr = free
    char name[80];                         // copied once at claim
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> total_ns{0};
    std::atomic<uint64_t> max_ns{0};
};
static OpBucket g_buckets[64];
static std::atomic<uint64_t> g_unbucketed_ops{0};
static std::atomic<uint64_t> g_unbucketed_ns{0};

// Bucket for `name`, claiming a free one on first sight; nullptr if the table is full.
static OpBucket* bucket_for(const char* name) {
    for (OpBucket& b : g_buckets) {
        const char* key = b.key.load(std::memory_order_acquire);
        if (key == nullptr) {
            const char* expected = nullptr;
            if (b.key.compare_exchange_strong(expected, name, std::memory_order_acq_rel)) {
                snprintf(b.name, sizeof(b.name), "%s", name); // copy the text once, at claim
                return &b;
            }
            key = expected; // lost the race: the winner's key
        }
        if (key == name) return &b;
    }
    return nullptr;
}

static void record_safepoint(const char* name, uint64_t dur_ns) {
    OpBucket* b = name ? bucket_for(name) : nullptr;
    if (!b) { // unnamed, or table full: fold into the overflow counters
        g_unbucketed_ops.fetch_add(1, std::memory_order_relaxed);
        g_unbucketed_ns.fetch_add(dur_ns, std::memory_order_relaxed);
        return;
    }
    b->count.fetch_add(1, std::memory_order_relaxed);
    b->total_ns.fetch_add(dur_ns, std::memory_order_relaxed);
    uint64_t prev = b->max_ns.load(std::memory_order_relaxed);
    while (dur_ns > prev &&
           !b->max_ns.compare_exchange_weak(prev, dur_ns, std::memory_order_relaxed)) {}
}

static void print_safepoint_summary() {
    fprintf(stderr, "[safepoint-summary] per-op wall-clock pauses (count, total, max):\n");
    int populated = 0;
    for (OpBucket& b : g_buckets) {
        if (!b.key.load(std::memory_order_acquire)) continue;
        populated++;
        uint64_t n = b.count.load();
        if (n == 0) continue;
        fprintf(stderr, "[safepoint-summary] %-40s count=%llu total=%.3fms max=%.3fms\n", b.name,
                (unsigned long long)n, b.total_ns.load() / 1e6, b.max_ns.load() / 1e6);
    }
    uint64_t un = g_unbucketed_ops.load();
    if (un > 0)
        fprintf(stderr, "[safepoint-summary] (unbucketed) count=%llu total=%.3fms\n",
                (unsigned long long)un, g_unbucketed_ns.load() / 1e6);
    if (populated == 0 && un == 0)
        fprintf(stderr, "[safepoint-summary] no named VM-op pauses recorded\n");
}

static bool replacement_prologue(void* op) {
    OpCtx& ctx = t_ctx;
    ctx.name = op_name(op);
    ctx.start_ns = now_ns();
    const OpVtableHooks* h = find_hooks(op);
    return h && h->orig_prologue ? h->orig_prologue(op) : true;
}

static void replacement_epilogue(void* op, bool op_succeeded) {
    uint64_t end_ns = now_ns();
    const OpVtableHooks* h = find_hooks(op);
    if (h && h->orig_epilogue) h->orig_epilogue(op, op_succeeded);
    OpCtx& ctx = t_ctx;
    if (!ctx.start_ns) return;
    uint64_t dur_ns = end_ns - ctx.start_ns;
    log_safepoint(ctx.name, (double)dur_ns / 1e6);
    record_safepoint(ctx.name, dur_ns);
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI GC events: unnamed "[safepoint] GC" lines (the only output when no
// vtable could be patched). Start and finish both run on the VM thread.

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

// Concrete VM op classes to hook. Patching the abstract VM_Operation vtable
// alone is INERT: virtual dispatch always goes through the concrete subclass
// vtable (e.g. VM_G1CollectFull's), which holds its own copy of the slot —
// swapping the base table's entry never changes any live call.
//
// The table deliberately spans every collector: G1, Serial, Parallel, Z and
// the generic GC ops, plus the thread/heap dump ops. Which collecting vtable
// is actually USED depends on the -XX:+Use*GC flag for the run, so absence of
// hits for a collector is expected; absence of the VTABLE is not (they are
// all compiled into libjvm regardless of the active collector).
//
// Impl-class anchor: ops that perform collections derive from VM_GC_Operation
// (which overrides doit_prologue/doit_epilogue); the concurrent-cycle and
// dump ops derive straight from VM_Operation. The anchor is therefore PROBED
// per class at load (VM_GC_Operation first, then VM_Operation) instead of
// being hard-coded — the wrong anchor silently shipped in round 4 and left
// VM_G1TryInitiateConcMark/Pause* unhooked while the load log still claimed
// success.
static const char* k_op_classes[] = {
    // G1
    "VM_G1CollectForAllocation",
    "VM_G1CollectFull",
    "VM_G1TryInitiateConcMark",
    "VM_G1PauseConcurrent",
    "VM_G1PauseRemark",
    "VM_G1PauseCleanup",
    // Serial
    "VM_SerialGCCollect",
    "VM_SerialCollectForAllocation",
    // JDK 21 Serial names (renamed to VM_Serial* in JDK 22+)
    "VM_GenCollectFull",
    "VM_GenCollectForAllocation",
    // Parallel (JDK 22+)
    "VM_ParallelGCCollect",
    "VM_ParallelCollectForAllocation",
    // JDK 21 Parallel names (renamed to VM_ParallelGCCollect in JDK 22+)
    "VM_ParallelGCSystemGC",
    "VM_ParallelGCFailedAllocation",
    // Generic / metadata-triggered GC
    "VM_CollectForAllocation",
    "VM_CollectForMetadataAllocation",
    // ZGC safepoint phases
    "VM_ZMarkStartYoung",
    "VM_ZMarkStartYoungAndOld",
    "VM_ZMarkEndYoung",
    "VM_ZMarkEndOld",
    "VM_ZRelocateStartYoung",
    "VM_ZRelocateStartOld",
    "VM_ZMarkFlushOperation",
    "VM_ZVerifyOld",
    // Thread / heap dump ops
    "VM_ThreadDump",
    "VM_PrintThreads",
    "VM_FindDeadlocks",
    "VM_HeapDumper",
};

// Anchors to try, most-derived first.
// Classes whose entry the linker folded into another function's symbol (e.g.
// JDK 27 VM_G1PauseRemark::doit_prologue == VM_Operation::doit_prologue under
// a different alias) cannot be resolved by name and are skipped with a debug
// line; the patch API (hotpatch) matches slots by symbol name only.
// VM_ZOperation: JDK 27+ gives the ZGC phases their own doit_prologue/epilogue.
static const char* k_anchor_classes[] = {"VM_GC_Operation", "VM_ZOperation", "VM_Operation"};

// Patch one concrete op class. Returns 1 if both hooks are live (vtable +
// originals recorded in g_op_hooks), 0 if the class is absent/uses a
// different implementation hierarchy (skipped quietly), -1 on hard failure.
// The impl anchor is probed: VM_GC_Operation for real collections, plain
// VM_Operation for concurrent-cycle and dump ops.
static int try_patch_class(const char* cls) {
    const size_t n = g_op_hooks_n.load(std::memory_order_relaxed);
    if (n >= sizeof(g_op_hooks) / sizeof(g_op_hooks[0])) return -1;
    // Each hook is probed independently: a class may override only one of the
    // two (VM_HeapDumper overrides doit_prologue but inherits doit_epilogue).
    // Anchors: VM_GC_Operation, VM_Operation (inherited implementation), then
    // the class itself (it overrides the hook, so the vtable slot holds the
    // class's own doit_prologue/doit_epilogue — VM_PrintThreads, VM_ThreadDump,
    // VM_HeapDumper). Probe misses are expected, so mute ERR noise.
    hp::SlotSpec pro_spec{};
    hp::SlotSpec epi_spec{};
    int pro_slot = -1;
    int epi_slot = -1;
    const char* impl_pro = nullptr;
    const char* impl_epi = nullptr;
    const char* anchors[] = {k_anchor_classes[0], k_anchor_classes[1], k_anchor_classes[2], cls};
    int saved_level = hp::g_log_level;
    hp::g_log_level = -1;
    for (const char* impl : anchors) {
        if (pro_slot < 0) {
            hp::SlotSpec sp{"libjvm", cls, "doit_prologue", nullptr, impl};
            int s = hp::find_vtable_slot(sp);
            if (s >= 0) {
                pro_spec = sp;
                pro_slot = s;
                impl_pro = impl;
            }
        }
        if (epi_slot < 0) {
            hp::SlotSpec sp{"libjvm", cls, "doit_epilogue", nullptr, impl};
            int s = hp::find_vtable_slot(sp);
            if (s >= 0) {
                epi_spec = sp;
                epi_slot = s;
                impl_epi = impl;
            }
        }
    }
    hp::g_log_level = saved_level;
    if (pro_slot < 0 || epi_slot < 0) {
        HP_DBG("safepoint-logger: no prologue/epilogue anchor matched vtable of %s — skipped", cls);
        return 0;
    }
    {
        // Publish the originals before the hooks can see this vtable.
        auto* sym =
            static_cast<void**>(hp::find_symbol("libjvm", hp::make_vtable_sym(cls).c_str()));
        if (!sym) return 0;
        void** vt = sym + 2; // Itanium: offset-to-top, RTTI, then the function slots
        g_op_hooks[n] = OpVtableHooks{vt, (prologue_fn_t)vt[pro_slot], (epilogue_fn_t)vt[epi_slot]};
        g_op_hooks_n.store(n + 1, std::memory_order_release);

        auto& pro = g_ctx.patch_vtable(pro_spec, (prologue_fn_t)replacement_prologue);
        if (!g_ctx.ok()) return -1;
        auto& epi = g_ctx.patch_vtable(epi_spec, (epilogue_fn_t)replacement_epilogue);
        if (!g_ctx.ok()) return -1;
        if (pro.orig != g_op_hooks[n].orig_prologue || epi.orig != g_op_hooks[n].orig_epilogue) {
            HP_ERR("safepoint-logger: %s vtable changed while patching", cls);
            return -1;
        }
        HP_DBG("safepoint-logger: hooked %s (prologue slot %d via %s, epilogue slot %d via %s)",
               cls, pro_slot, impl_pro, epi_slot, impl_epi);
        return 1;
    }
}

static bool patch_all() {
    // VM_Operation::name() const — scan for the slot across base and concrete classes.
    // On macOS, the base vtable scan works (no null pure-virtual entries in Mach-O).
    // On Linux ELF, pure-virtual entries in the base vtable are NULL and break the scan
    // early; use concrete subclass vtables instead (slot index is identical across all
    // concrete subclasses in a single-inheritance hierarchy).
    // The muted first probe (VM_Operation) is expected to fail on Linux; subsequent
    // concrete-class probes are logged normally so failures are visible.
    {
        int saved = hp::g_log_level;
        hp::g_log_level = -1; // VM_Operation base vtable probe: expected to fail on Linux
        g_slot_vm_op_name = hp::find_vtable_slot(
            hp::SlotSpec{"libjvm", "VM_Operation", "name", "const", "VM_Operation"});
        hp::g_log_level = saved;
        if (g_slot_vm_op_name >= 0)
            HP_INFO("safepoint-logger: VM_Operation::name() found at slot %d (via VM_Operation)",
                    g_slot_vm_op_name);
    }
    // Linux fallback: probe concrete subclasses.  Runs only if the base probe failed.
    static const char* k_name_fallback_classes[] = {"VM_G1CollectForAllocation", "VM_GC_Operation",
                                                    "VM_SerialGCCollect", nullptr};
    for (const char* cls : k_name_fallback_classes) {
        if (g_slot_vm_op_name >= 0) break;
        if (!cls) break;
        g_slot_vm_op_name =
            hp::find_vtable_slot(hp::SlotSpec{"libjvm", cls, "name", "const", "VM_Operation"});
        if (g_slot_vm_op_name >= 0)
            HP_INFO("safepoint-logger: VM_Operation::name() found at slot %d (via %s)",
                    g_slot_vm_op_name, cls);
    }
    if (g_slot_vm_op_name < 0) {
        HP_ERR("safepoint-logger: could not resolve VM_Operation::name() slot — names unavailable");
    }

    int n_patched = 0;
    for (const char* cls : k_op_classes) {
        int r = try_patch_class(cls);
        if (r < 0) {
            HP_ERR("safepoint-logger: vtable patch failed — falling back to JVMTI GC events");
            g_ctx.revert_all();
            return false;
        }
        n_patched += r;
    }
    if (n_patched == 0) {
        HP_ERR("safepoint-logger: no concrete VM op vtables patched — falling back to JVMTI GC "
               "events");
        return false;
    }

    g_patched.store(true, std::memory_order_release);
    HP_INFO("safepoint-logger: patched doit_prologue+doit_epilogue on %d concrete VM op classes",
            n_patched);
    return true;
}

static std::atomic<bool> g_cleaned{false};

static void revert_all() {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;
    bool was_patched = g_patched.exchange(false);
    // g_ctx.shutdown() = revert + delete + disarm the static-dtor path; without
    // it the ~AgentContext at CRT teardown logged a spurious "0 patches reverted".
    g_ctx.shutdown();
    if (was_patched) HP_INFO("safepoint-logger: patches reverted");
}

// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    patch_all();
}
static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    print_safepoint_summary();
    revert_all();
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    HP_INFO("safepoint-logger: loading (VM_Operation vtable patch + JVMTI GC fallback)");

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("safepoint-logger: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }

    jvmtiCapabilities caps{};
    caps.can_generate_garbage_collection_events = 1;
    if (!hp::add_capabilities(jvmti, "safepoint-logger", &caps))
        HP_ERR("safepoint-logger: GC events unavailable — JVMTI fallback disabled");

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.GarbageCollectionStart = on_gc_start;
    cbs.GarbageCollectionFinish = on_gc_finish;
    if (!hp::setup_events(jvmti, "safepoint-logger", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH,
                           JVMTI_EVENT_GARBAGE_COLLECTION_START,
                           JVMTI_EVENT_GARBAGE_COLLECTION_FINISH}))
        return JNI_ERR;
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    revert_all(); // same cleanup path as VMDeath
}
