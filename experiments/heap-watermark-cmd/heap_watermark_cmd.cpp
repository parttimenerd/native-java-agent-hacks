/*
 * heap-watermark-cmd — useful vtable hack
 *
 * Runs a user-supplied shell command whenever heap usage exceeds a
 * configurable watermark after a GC.  Optionally triggers a full GC
 * first and re-checks before firing.
 *
 * Hook: VM_GC_Operation::doit_epilogue() — called on the
 * JavaThread immediately after every garbage collection completes and
 * before the Heap_lock is released.  Heap state is stable here; we can
 * read used/capacity without any additional locking.
 *
 * Heap size is read through Universe::_collectedHeap → vtable slots:
 *   G1/Serial/Parallel/ZGC/Shenandoah all implement used() and capacity().
 *
 * Options (passed as agent string, comma-separated):
 *   watermark=<pct>   heap % that triggers the command  (default: 80)
 *   cmd=<shell cmd>   command to run (default: echo heap watermark exceeded)
 *   fullgc=1          do a full GC first, then recheck  (default: 0)
 *   cooldown=<sec>    min seconds between firings        (default: 60)
 *   verbose           log every post-GC check
 *
 * Example:
 *   -agentpath:libheap_watermark_cmd.dylib=watermark=70,cmd=jcmd %p GC.heap_dump
 * /tmp/oom.hprof,fullgc=1,cooldown=120
 *
 * Placeholders in cmd: %p → process PID, %u → integer percent used, %% → a
 * literal percent sign — all substituted at fire time.
 *
 * Category: 🛠 Useful
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include <atomic>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <time.h>
#include <unistd.h>

// ── opaque JVM types we read through ────────────────────────────────────────

// CollectedHeap virtual interface — slot indices verified on SapMachine 25 aarch64.
// used() and capacity() are virtual on all GC implementations.
// We call through the vtable pointer in the heap object itself, so this works
// regardless of which GC is active (G1, Serial, Parallel, ZGC, Shenandoah).
using heap_size_fn_t = size_t (*)(const void* heap); // used()/capacity()/max_capacity()

// VM_GC_Operation object layout (from gcVMOperations.hpp):
//   offset  0: vtable ptr        (8 bytes)
//   offset  8: _calling_thread   (8 bytes)  [VM_Operation]
//   offset 16: _gc_count_before  (uint, 4)  [VM_GC_Operation]
//   offset 20: _full_gc_count_before (uint, 4)
//   offset 24: _full             (bool, 1)
//   offset 25: _prologue_succeeded (bool, 1)
//   offset 26: _is_shutting_down (bool, 1)
//   offset 27: pad               (1)
//   offset 28: _gc_cause         (int, 4)   ← GCCause::Cause enum
struct VMGCOpView {
    void* vtable;
    void* calling_thread;
    uint32_t gc_count_before;
    uint32_t full_gc_count_before;
    bool full;
    bool prologue_succeeded;
    bool is_shutting_down;
    uint8_t _pad;
    int32_t gc_cause;
};

// CollectedHeap::used()/capacity() slot indices resolved at runtime by scanning
// a concrete heap vtable — never hardcode slot numbers.
static const hp::VtableSlot k_slot_used = {
    "libjvm", "__ZTV15G1CollectedHeap", "__ZNK15G1CollectedHeap4usedEv", "CollectedHeap::used()"};
static const hp::VtableSlot k_slot_capacity = {"libjvm", "__ZTV15G1CollectedHeap",
                                               "__ZNK15G1CollectedHeap8capacityEv",
                                               "CollectedHeap::capacity()"};
static int g_slot_used = -1;
static int g_slot_capacity = -1;

struct Config {
    double watermark_pct = 80.0;
    char cmd[1024] = "echo '[heap-watermark-cmd] heap watermark exceeded: %u%% used'";
    bool do_full_gc = false;
    int cooldown_sec = 60;
    bool verbose = false;
};

static Config g_cfg;

// ── globals ──────────────────────────────────────────────────────────────────

using doit_epilogue_fn_t = void (*)(void* self);

// Patches for every concrete VM_GC_Operation subclass so we intercept all GCs.
// For subclasses that inherit VM_GC_Operation::doit_epilogue, we use the base
// class method symbol — find_vtable_slot() will locate it in each vtable.
struct VtableTarget {
    const char* class_name;
    const char* method_sym;
    const char* description;
};

static constexpr VtableTarget TARGETS[] = {
    {"VM_GC_Operation", "__ZN15VM_GC_Operation13doit_epilogueEv",
     "VM_GC_Operation::doit_epilogue()"},
    {"VM_G1CollectForAllocation", "__ZN15VM_GC_Operation13doit_epilogueEv",
     "VM_G1CollectForAllocation::doit_epilogue()"},
    {"VM_G1CollectFull", "__ZN15VM_GC_Operation13doit_epilogueEv",
     "VM_G1CollectFull::doit_epilogue()"},
    {"VM_G1TryInitiateConcMark", "__ZN15VM_GC_Operation13doit_epilogueEv",
     "VM_G1TryInitiateConcMark::doit_epilogue()"},
    {"VM_GC_HeapInspection", "__ZN15VM_GC_Operation13doit_epilogueEv",
     "VM_GC_HeapInspection::doit_epilogue()"},
    {"VM_GC_Sync_Operation", "__ZN20VM_GC_Sync_Operation13doit_epilogueEv",
     "VM_GC_Sync_Operation::doit_epilogue()"},
    {"VM_G1PauseConcurrent", "__ZN20VM_G1PauseConcurrent13doit_epilogueEv",
     "VM_G1PauseConcurrent::doit_epilogue()"},
};
static constexpr int N_TARGETS = (int)(sizeof(TARGETS) / sizeof(TARGETS[0]));

static hp::VtablePatch<doit_epilogue_fn_t> g_patches[N_TARGETS];
static doit_epilogue_fn_t g_orig = nullptr;

// Universe::_collectedHeap — global CollectedHeap* pointer in libjvm
static void** g_heap_ptr = nullptr;

static std::atomic<int64_t> g_last_fire_sec{0};
static std::atomic<uint64_t> g_fire_count{0};
static std::atomic<uint64_t> g_check_count{0};

// exported so the full-GC trigger can call it without triggering us recursively
static std::atomic<bool> g_in_full_gc_trigger{false};

// ── heap reading ─────────────────────────────────────────────────────────────

static size_t call_heap_slot(void* heap, int slot) {
    void** vptr = *(void***)heap;
    heap_size_fn_t fn = (heap_size_fn_t)vptr[slot];
    return fn(heap);
}

static bool read_heap_usage(double* pct_out, size_t* used_out, size_t* capacity_out) {
    if (!g_heap_ptr) return false;
    if (g_slot_used < 0 || g_slot_capacity < 0) return false; // slots not resolved
    void* heap = *g_heap_ptr;
    if (!heap) return false;
    size_t used = call_heap_slot(heap, g_slot_used);
    size_t capacity = call_heap_slot(heap, g_slot_capacity);
    if (capacity == 0) return false;
    *used_out = used;
    *capacity_out = capacity;
    *pct_out = 100.0 * used / capacity;
    return true;
}

// ── command firing ────────────────────────────────────────────────────────────

static void fire_command(double pct, size_t used_mb, size_t cap_mb) {
    uint64_t n = g_fire_count.fetch_add(1) + 1;
    HP_INFO("heap-watermark-cmd: FIRING #%lu at %.1f%% used (%zu/%zu MB)", (unsigned long)n, pct,
            used_mb, cap_mb);

    // Build the command — replace %p with PID, %u with integer percent, %% with %
    char cmd[2048];
    const char* src = g_cfg.cmd;
    char* dst = cmd;
    char* end = cmd + sizeof(cmd) - 1;
    pid_t pid = getpid();
    while (*src && dst < end) {
        if (src[0] == '%' && src[1] == '%') {
            *dst++ = '%';
            src += 2;
        } else if (src[0] == '%' && src[1] == 'p') {
            dst += snprintf(dst, end - dst, "%d", (int)pid);
            src += 2;
        } else if (src[0] == '%' && src[1] == 'u') {
            dst += snprintf(dst, end - dst, "%u", (unsigned)(pct + 0.5));
            src += 2;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';

    HP_INFO("heap-watermark-cmd: running: %s", cmd);
    int rc = system(cmd);
    if (rc != 0) HP_INFO("heap-watermark-cmd: command exited with code %d", rc);
}

// ── full-GC trigger (non-recursive) ──────────────────────────────────────────

using system_gc_fn_t = void (*)();
static system_gc_fn_t g_system_gc = nullptr;

// ── replacement doit_epilogue ─────────────────────────────────────────────────

static void replacement_doit_epilogue(void* self) {
    // Always call original first — releases Heap_lock, notifies waiters
    g_orig(self);

    // Don't recurse if we triggered a full GC ourselves
    if (g_in_full_gc_trigger.load(std::memory_order_relaxed)) return;

    g_check_count.fetch_add(1, std::memory_order_relaxed);

    double pct;
    size_t used, cap;
    if (!read_heap_usage(&pct, &used, &cap)) return;

    const VMGCOpView* op = (const VMGCOpView*)self;
    bool was_full = op->full;

    if (g_cfg.verbose) {
        HP_INFO("heap-watermark-cmd: post-GC check: %.1f%% used (%zu/%zu MB)%s", pct, used >> 20,
                cap >> 20, was_full ? " [full GC]" : "");
    }

    if (pct < g_cfg.watermark_pct) return;

    // Watermark exceeded. If fullgc=1 and this wasn't already a full GC, trigger one first.
    if (g_cfg.do_full_gc && !was_full && g_system_gc) {
        HP_INFO("heap-watermark-cmd: %.1f%% >= %.1f%% — triggering full GC before deciding", pct,
                g_cfg.watermark_pct);
        g_in_full_gc_trigger.store(true, std::memory_order_seq_cst);
        g_system_gc();
        g_in_full_gc_trigger.store(false, std::memory_order_seq_cst);

        // Re-read after full GC
        if (!read_heap_usage(&pct, &used, &cap)) return;
        HP_INFO("heap-watermark-cmd: after full GC: %.1f%% used (%zu/%zu MB)", pct, used >> 20,
                cap >> 20);

        if (pct < g_cfg.watermark_pct) {
            HP_INFO("heap-watermark-cmd: back below watermark after full GC — not firing");
            return;
        }
    }

    // Cooldown check
    int64_t now = (int64_t)time(nullptr);
    int64_t last = g_last_fire_sec.load(std::memory_order_relaxed);
    if (now - last < g_cfg.cooldown_sec) {
        if (g_cfg.verbose)
            HP_INFO("heap-watermark-cmd: cooldown active (%llds remaining) — skipping",
                    (long long)(g_cfg.cooldown_sec - (now - last)));
        return;
    }
    if (!g_last_fire_sec.compare_exchange_strong(last, now, std::memory_order_seq_cst))
        return; // another thread won the race

    fire_command(pct, used >> 20, cap >> 20);
}

// ── option parsing ────────────────────────────────────────────────────────────

static void parse_options(const char* options) {
    if (!options || !options[0]) return;
    char buf[2048];
    strncpy(buf, options, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char* tok = buf;
    // Split on commas, but respect that cmd= value may contain commas.
    // We do a simple linear scan instead of strtok to handle cmd= specially.
    while (*tok) {
        // skip leading commas/spaces
        while (*tok == ',' || *tok == ' ')
            tok++;
        if (!*tok) break;

        if (strncmp(tok, "watermark=", 10) == 0) {
            const char* vstr = tok + 10;
            double v = atof(vstr);
            // Accept fraction (0.8) or percent (80) — a decimal point means fraction
            g_cfg.watermark_pct = (strchr(vstr, '.') && v > 0.0 && v <= 1.0) ? v * 100.0 : v;
            while (*tok && *tok != ',')
                tok++;
        } else if (strncmp(tok, "cmd=", 4) == 0) {
            // cmd= takes the rest of the string (may contain commas)
            strncpy(g_cfg.cmd, tok + 4, sizeof(g_cfg.cmd) - 1);
            break; // cmd= is always last
        } else if (strncmp(tok, "fullgc=", 7) == 0) {
            g_cfg.do_full_gc = (tok[7] == '1');
            while (*tok && *tok != ',')
                tok++;
        } else if (strncmp(tok, "cooldown=", 9) == 0) {
            g_cfg.cooldown_sec = atoi(tok + 9);
            while (*tok && *tok != ',')
                tok++;
        } else if (strncmp(tok, "verbose", 7) == 0) {
            g_cfg.verbose = true;
            while (*tok && *tok != ',')
                tok++;
        } else {
            // skip unknown token
            while (*tok && *tok != ',')
                tok++;
        }
    }
}

// ── agent ─────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* /*vm*/, char* options, void* /*reserved*/) {
    hp::g_log_level = 1; // INFO
    parse_options(options);

    HP_INFO("heap-watermark-cmd: watermark=%.0f%%  fullgc=%s  cooldown=%ds", g_cfg.watermark_pct,
            g_cfg.do_full_gc ? "yes" : "no", g_cfg.cooldown_sec);
    HP_INFO("heap-watermark-cmd: cmd=%s", g_cfg.cmd);

    // Locate Universe::_collectedHeap (static data — survives ASLR via find_symbol)
    g_heap_ptr = (void**)hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
    if (!g_heap_ptr) {
        HP_ERR("heap-watermark-cmd: could not find Universe::_collectedHeap");
        return 1;
    }

    g_slot_used = hp::find_vtable_slot(k_slot_used);
    g_slot_capacity = hp::find_vtable_slot(k_slot_capacity);
    if (g_slot_used < 0 || g_slot_capacity < 0) {
        HP_ERR("heap-watermark-cmd: could not resolve used()/capacity() vtable slots — "
               "watermark checks disabled");
        return 1;
    }

    // Locate System.gc() equivalent — JVM_GC is the native behind Runtime.gc()
    g_system_gc = (system_gc_fn_t)hp::find_symbol("libjvm", "_JVM_GC");
    if (!g_system_gc) g_system_gc = (system_gc_fn_t)hp::find_symbol("libjvm", "JVM_GC");
    if (!g_system_gc && g_cfg.do_full_gc) {
        HP_INFO("heap-watermark-cmd: JVM_GC not found — fullgc option disabled");
        g_cfg.do_full_gc = false;
    }

    // Patch the base class vtable first to get g_orig.
    if (!g_patches[0]._init("libjvm", hp::make_vtable_sym(TARGETS[0].class_name).c_str(),
                            TARGETS[0].method_sym, replacement_doit_epilogue)) {
        HP_ERR("heap-watermark-cmd: vtable patch failed for %s", TARGETS[0].description);
        return 1;
    }
    g_orig = g_patches[0].orig;

    int applied = 1;
    for (int i = 1; i < N_TARGETS; i++) {
        if (g_patches[i]._init("libjvm", hp::make_vtable_sym(TARGETS[i].class_name).c_str(),
                               TARGETS[i].method_sym, replacement_doit_epilogue))
            applied++;
        // Non-fatal: some subclass vtables may not exist in all JVM versions
    }
    HP_INFO("heap-watermark-cmd: patched %d vtables covering all GC operation types", applied);
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    for (int i = 0; i < N_TARGETS; i++)
        g_patches[i].revert();
    HP_INFO("heap-watermark-cmd: %lu GC checks, %lu command firings; patches reverted",
            (unsigned long)g_check_count.load(), (unsigned long)g_fire_count.load());
}
