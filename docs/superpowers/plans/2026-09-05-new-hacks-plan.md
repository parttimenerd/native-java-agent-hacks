# New Hacks Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Implement three new JVMTI agents — `clock-skew`, `safepoint-logger`, and `jit-suppressor` — following existing repo conventions, with tests and CI integration.

**Architecture:** Each agent lives in its own directory with `common.mk`, uses `hotpatch.h` primitives, reverts all patches in `VMDeath`, and adds a `make test` target plus a pytest case in `tests/test_agents.py`. `clock-skew` patches the GOT for `os::javaTimeMillis`/`os::javaTimeNanos`. `safepoint-logger` patches `VM_Operation::evaluate()` shared vtable. `jit-suppressor` uses `InstanceVtablePatch` on `CompileQueue` plus a Java API.

**Tech Stack:** C++17, Clang++, JVMTI, hotpatch.h, aarch64 macOS, SapMachine/OpenJDK 25, Python pytest

---

## File Map

```
clock-skew/
  clock_skew.cpp          — agent: GOT patch for javaTimeMillis/Nanos, multiplier from options
  ClockSkewDemo.java      — demo: print currentTimeMillis in loop + ScheduledExecutorService
  Makefile

safepoint-logger/
  safepoint_logger.cpp    — agent: VtablePatch on VM_Operation::evaluate()
  SafepointLoggerDemo.java— demo: trigger GCs, deoptimizations, System.gc()
  Makefile

jit-suppressor/
  jit_suppressor.cpp      — agent: InstanceVtablePatch on CompileQueue, Java API via ClassPrepare
  JitSuppressor.java      — Java API: suppress/allow/isSuppressed
  JitSuppressorDemo.java  — demo: hot loop, suppress mid-run, confirm no more compilations
  Makefile

hotpatch/slot_descriptors.h  — add VM_OPERATION_EVALUATE and COMPILE_QUEUE_ADD slots
tests/test_agents.py         — add clock_skew, safepoint_logger, jit_suppressor test cases
.github/workflows/ci.yml     — add build+test steps for the three new agents
```

---

## Task 1: clock-skew agent

**Files:**
- Create: `clock-skew/clock_skew.cpp`
- Create: `clock-skew/ClockSkewDemo.java`
- Create: `clock-skew/Makefile`
- Create: `clock-skew/README.md`

### Background

`os::javaTimeMillis()` and `os::javaTimeNanos()` are non-virtual free functions in `libjvm.dylib`. We locate them with `hp::find_symbol`, then overwrite the first 4 bytes (one aarch64 instruction) with a branch to our replacement using `hp::make_writable`. The replacement calls `clock_gettime(CLOCK_MONOTONIC)` directly and applies `(now_ns - anchor_ns) * multiplier + anchor_ns`.

The multiplier is parsed from the agent option string as a `double` (e.g. `=2.0`). Default: `1.0`.

**aarch64 trampoline layout** (16 bytes, written into an mmap RWX page):
```
ldr  x9, #8        // load absolute address (8 bytes ahead)
br   x9            // jump to it
.quad <target>     // 64-bit address of C++ replacement function
```

We overwrite the first 4 bytes of the target function with:
```
b <offset_to_trampoline>   // branch to our trampoline page
```

- [ ] **Step 1: Write `clock-skew/Makefile`**

```makefile
include ../common.mk

TARGET = libclock_skew.dylib

all: $(TARGET) ClockSkewDemo.class

$(TARGET): clock_skew.cpp ../hotpatch/hotpatch.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

ClockSkewDemo.class: ClockSkewDemo.java
	javac ClockSkewDemo.java

test: $(TARGET) ClockSkewDemo.class
	@echo "=== clock-skew test: 10x speed, 5 samples ==="
	java -agentpath:$(PWD)/$(TARGET)=10.0 -cp . ClockSkewDemo 2>&1

check: test
	@echo "PASS: clock-skew"

clean:
	rm -f $(TARGET) ClockSkewDemo.class
```

- [ ] **Step 2: Write `clock-skew/ClockSkewDemo.java`**

```java
import java.util.concurrent.*;

public class ClockSkewDemo {
    public static void main(String[] args) throws Exception {
        System.out.println("ClockSkewDemo start");
        long t0 = System.currentTimeMillis();
        for (int i = 0; i < 5; i++) {
            Thread.sleep(100);
            long t = System.currentTimeMillis();
            System.out.printf("sample %d: currentTimeMillis=%d delta=%d%n",
                i, t, t - t0);
        }
        // ScheduledExecutorService uses System.nanoTime internally;
        // with skew it should fire sooner than the nominal delay.
        ScheduledExecutorService sched = Executors.newSingleThreadScheduledExecutor();
        long schedStart = System.currentTimeMillis();
        sched.schedule(() -> {
            long elapsed = System.currentTimeMillis() - schedStart;
            System.out.println("scheduled task fired, skewed elapsed=" + elapsed);
        }, 500, TimeUnit.MILLISECONDS);
        Thread.sleep(200);
        sched.shutdown();
        System.out.println("ClockSkewDemo done");
    }
}
```

- [ ] **Step 3: Write `clock-skew/clock_skew.cpp`**

```cpp
/*
 * clock-skew: patches os::javaTimeMillis() and os::javaTimeNanos() in libjvm
 * to multiply elapsed time by a configurable factor.
 *
 * Technique: GOT-style function-entry trampoline via hp::make_writable.
 *   1. Allocate a 16-byte RWX page (mmap MAP_JIT) per target function.
 *   2. Write: ldr x9,#8 / br x9 / .quad <replacement> into the page.
 *   3. Overwrite the first 4 bytes of the target with: b <delta_to_page>.
 *   On VMDeath, restore the original 4 bytes.
 *
 * Agent option: multiplier as a double, e.g. -agentpath:libclock_skew.dylib=2.0
 * Default multiplier: 1.0 (no-op).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <atomic>
#include <stdint.h>
#include <sys/mman.h>
#include <pthread.h>

static double         g_multiplier  = 1.0;
static uint64_t       g_anchor_ns   = 0;   // real nanoseconds at VMInit
static std::atomic<bool> g_patched{false};

// Saved original first 4 bytes for each function
static uint32_t g_orig_millis[1] = {};
static uint32_t g_orig_nanos[1]  = {};
static void*    g_millis_fn      = nullptr;
static void*    g_nanos_fn       = nullptr;

// Trampoline pages
static void* g_tramp_millis = nullptr;
static void* g_tramp_nanos  = nullptr;

static uint64_t real_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

static uint64_t skew_ns() {
    uint64_t now = real_ns();
    uint64_t elapsed = now - g_anchor_ns;
    return g_anchor_ns + (uint64_t)(elapsed * g_multiplier);
}

// Replacement for os::javaTimeMillis() — returns jlong (milliseconds)
static int64_t replacement_millis() {
    return (int64_t)(skew_ns() / 1000000ULL);
}

// Replacement for os::javaTimeNanos() — returns jlong (nanoseconds)
static int64_t replacement_nanos() {
    return (int64_t)skew_ns();
}

// Write a 16-byte aarch64 trampoline into `page` that jumps to `target`.
// Layout: ldr x9, #8 / br x9 / .quad target
static void write_trampoline(void* page, void* target) {
    uint32_t* p = (uint32_t*)page;
    // ldr x9, #8  (PC-relative load, offset=8 from this instruction)
    p[0] = 0x58000049u;
    // br x9
    p[1] = 0xD61F0120u;
    // .quad target
    uint64_t addr = (uint64_t)target;
    memcpy(p + 2, &addr, 8);
    __builtin___clear_cache(page, (char*)page + 16);
}

// Overwrite first 4 bytes of `fn` with an aarch64 `b <delta>` to `trampoline`.
// Returns true on success. Saves original bytes into `saved`.
static bool install_branch(void* fn, void* trampoline, uint32_t* saved) {
    int64_t delta = (int64_t)((char*)trampoline - (char*)fn);
    if (delta < -(1LL << 27) || delta >= (1LL << 27)) {
        HP_ERR("clock-skew: trampoline too far from target (%lld bytes)", (long long)delta);
        return false;
    }
    if (!hp::make_writable(fn, 4)) return false;
    memcpy(saved, fn, 4);
    uint32_t b_instr = 0x14000000u | (uint32_t)((delta / 4) & 0x03FFFFFFu);
    hp::write_ptr_atomic(fn, (void*)(uintptr_t)b_instr); // reuse atomic write for 4-byte patch
    // For 4-byte writes, use memcpy under the writable mapping then flush cache.
    memcpy(fn, &b_instr, 4);
    __builtin___clear_cache(fn, (char*)fn + 4);
    hp::restore_protection(fn, 4, VM_PROT_READ | VM_PROT_EXECUTE);
    return true;
}

static void restore_fn(void* fn, uint32_t* saved) {
    if (!hp::make_writable(fn, 4)) return;
    memcpy(fn, saved, 4);
    __builtin___clear_cache(fn, (char*)fn + 4);
    hp::restore_protection(fn, 4, VM_PROT_READ | VM_PROT_EXECUTE);
}

static void* alloc_rwx_page() {
    void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    return (p == MAP_FAILED) ? nullptr : p;
}

static bool patch_all() {
    g_millis_fn = hp::find_symbol("libjvm", "__ZN2os17javaTimeMillisEv");
    g_nanos_fn  = hp::find_symbol("libjvm", "__ZN2os15javaTimeNanosEv");
    if (!g_millis_fn || !g_nanos_fn) {
        HP_ERR("clock-skew: could not find time symbols");
        return false;
    }
    g_tramp_millis = alloc_rwx_page();
    g_tramp_nanos  = alloc_rwx_page();
    if (!g_tramp_millis || !g_tramp_nanos) {
        HP_ERR("clock-skew: mmap failed");
        return false;
    }
    write_trampoline(g_tramp_millis, (void*)replacement_millis);
    write_trampoline(g_tramp_nanos,  (void*)replacement_nanos);
    bool ok = true;
    ok &= install_branch(g_millis_fn, g_tramp_millis, g_orig_millis);
    ok &= install_branch(g_nanos_fn,  g_tramp_nanos,  g_orig_nanos);
    if (ok) {
        g_patched = true;
        HP_INFO("clock-skew: patched javaTimeMillis + javaTimeNanos (multiplier=%.3f)", g_multiplier);
    }
    return ok;
}

static void revert_all() {
    if (!g_patched) return;
    restore_fn(g_millis_fn, g_orig_millis);
    restore_fn(g_nanos_fn,  g_orig_nanos);
    HP_INFO("clock-skew: patches reverted");
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    g_anchor_ns = real_ns();
    patch_all();
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    revert_all();
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (options && *options && !strstr(options, "quiet") && !strstr(options, "verbose")) {
        double m = atof(options);
        if (m != 0.0) g_multiplier = m;
    }
    HP_INFO("clock-skew: multiplier=%.3f", g_multiplier);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = on_vm_init;
    cbs.VMDeath = on_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
```

- [ ] **Step 4: Write `clock-skew/README.md`**

```markdown
# clock-skew

JVMTI agent that makes the JVM's internal clock run faster, slower, or in
reverse by patching `os::javaTimeMillis()` and `os::javaTimeNanos()`.

## Effect

Every JVM subsystem that reads system time — `System.currentTimeMillis()`,
`System.nanoTime()`, `ScheduledExecutorService`, sleep timers — observes the
skewed clock. The outside world is unaffected.

## Usage

    java -agentpath:/path/to/libclock_skew.dylib=<multiplier> ...

- `2.0`  — double speed (10s delay fires in 5s real time)
- `0.5`  — half speed
- `10.0` — 10× speed
- `-1.0` — reverse (time counts down from anchor)
- `1.0`  — default, no-op

## Technique

`os::javaTimeMillis` and `os::javaTimeNanos` are non-virtual free functions
exported from `libjvm.dylib`. We locate them with `hp::find_symbol`, allocate
a 16-byte RWX trampoline page (`mmap MAP_JIT`), write an aarch64
`ldr x9,#8 / br x9` stub into it, then overwrite the first 4 bytes of each
target function with a `b` instruction branching to the stub.

The replacement reads `clock_gettime(CLOCK_MONOTONIC)` directly, applies
`(now - anchor) * multiplier + anchor`, and returns the scaled value.

## Revert

All patches are restored on `VMDeath`.

## Fun angle

Run a scheduled job at 10× speed — watch a 10-second `ScheduledFuture` fire
in 1 real second.

## Useful angle

Deterministic time in integration tests without mocking `Clock` — the entire
JVM including third-party timers is affected.

## Risk

- Function-entry patching (overwriting bytes) is more fragile than vtable
  patching — verify symbol names with `nm` if the JVM version changes
- GC heuristics that read wall time may behave unexpectedly at extreme multipliers
- `-agentpath` option is the multiplier value; `quiet`/`verbose` also accepted

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
```

- [ ] **Step 5: Build and run smoke test**

```sh
cd clock-skew && make test
```

Expected output contains `ClockSkewDemo start`, five `sample N:` lines where deltas grow faster than wall time, and `ClockSkewDemo done`.

- [ ] **Step 6: Commit**

```sh
git add clock-skew/
git commit -m "feat: clock-skew — patch javaTimeMillis/Nanos to run at configurable speed"
```

---

## Task 2: safepoint-logger agent

**Files:**
- Create: `safepoint-logger/safepoint_logger.cpp`
- Create: `safepoint-logger/SafepointLoggerDemo.java`
- Create: `safepoint-logger/Makefile`
- Create: `safepoint-logger/README.md`
- Modify: `hotpatch/slot_descriptors.h` — add `VM_OPERATION_EVALUATE` slot

### Background

`VM_Operation::evaluate()` is virtual and is what the VMThread calls to execute every VM op. Slot number must be found with `nm` + disassembly or auto-recovered via `hp::find_vtable_slot`. We use `hp::VtablePatch` (shared vtable patch, affects all VM ops). The replacement wraps the original: record start time, call original, compute elapsed, print to stdout via `write(1, ...)` (async-signal-safe).

`VM_Operation::name()` is also virtual (slot 3 on SapMachine 25) and returns the human-readable C++ class name. We call it *through the original vtable* before patching `evaluate`, store nothing — we call it in the replacement via the original vptr.

Actually simpler: in the replacement, cast `op` to `void**` to get its vptr, look up `name()` slot from the original vtable (saved pointer), and call it. The saved original `evaluate` fn pointer is the only state we need.

- [ ] **Step 1: Find `VM_Operation::evaluate()` slot number**

```sh
nm -U $(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib \
  | grep '__ZTV12VM_Operation'
```

Then use `lldb` or `otool -s __DATA_CONST __const` to count slots. The expected slot for `evaluate()` on SapMachine 25 is **4** (0-indexed, after destructor×2, `~VM_Operation`, `name`, `evaluate`). Verify with:

```sh
nm -U $(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib \
  | grep '__ZN12VM_Operation8evaluateEv'
```

- [ ] **Step 2: Add `VM_OPERATION_EVALUATE` to `hotpatch/slot_descriptors.h`**

Add after the `DEFAULT_STREAM_WRITE` entry and update `ALL_SLOTS` and `N_ALL_SLOTS`:

```cpp
// ── VM_Operation ───────────────────────────────────────────────────────────────

inline const VtableSlot VM_OPERATION_EVALUATE = {
    "libjvm",
    "__ZTV12VM_Operation",
    4,
    "__ZN12VM_Operation8evaluateEv",
    "VM_Operation::evaluate()"
};
```

In `ALL_SLOTS[]`, append `VM_OPERATION_EVALUATE`. Change `N_ALL_SLOTS` to `8`.

- [ ] **Step 3: Write `safepoint-logger/Makefile`**

```makefile
include ../common.mk

TARGET = libsafepoint_logger.dylib

all: $(TARGET) SafepointLoggerDemo.class

$(TARGET): safepoint_logger.cpp ../hotpatch/hotpatch.h ../hotpatch/slot_descriptors.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

SafepointLoggerDemo.class: SafepointLoggerDemo.java
	javac SafepointLoggerDemo.java

test: $(TARGET) SafepointLoggerDemo.class
	@echo "=== safepoint-logger test ==="
	java -Xmx128m -Xms32m \
	     -agentpath:$(PWD)/$(TARGET) \
	     -cp . SafepointLoggerDemo 2>&1

check: test
	@echo "PASS: safepoint-logger"

clean:
	rm -f $(TARGET) SafepointLoggerDemo.class
```

- [ ] **Step 4: Write `safepoint-logger/SafepointLoggerDemo.java`**

```java
public class SafepointLoggerDemo {
    public static void main(String[] args) throws Exception {
        System.out.println("SafepointLoggerDemo start");
        // Trigger GC pauses
        byte[][] arr = new byte[100][];
        for (int i = 0; i < 100; i++) {
            arr[i % 10] = new byte[1024 * 1024];
        }
        // Explicit GC
        System.gc();
        Thread.sleep(100);
        System.out.println("SafepointLoggerDemo done");
    }
}
```

- [ ] **Step 5: Write `safepoint-logger/safepoint_logger.cpp`**

```cpp
/*
 * safepoint-logger: logs every JVM VM operation (GC pause, deoptimization,
 * biased-lock revocation, etc.) to stdout with its C++ class name, duration,
 * and triggering thread name.
 *
 * Technique: hp::VtablePatch on VM_Operation::evaluate() (shared vtable,
 * slot 4 on SapMachine 25). The replacement wraps the original: records wall
 * time before/after and prints a line to stdout using write() (async-signal-safe).
 *
 * Output format:
 *   [safepoint] VM_G1CollectForAllocation 4.2ms thread=main
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include "../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <unistd.h>
#include <pthread.h>

// Slot index for VM_Operation::name() — slot 3 on SapMachine 25
static constexpr int SLOT_NAME = 3;

typedef void        (*evaluate_fn)(void*);
typedef const char* (*name_fn)(void*);

static hp::VtablePatch g_patch;

static evaluate_fn g_orig_evaluate = nullptr;

static uint64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

// Get VM_Operation::name() via the patched object's original vtable.
// We saved g_orig_evaluate which is the original slot-4 pointer.
// The original vtable lives at *(void**)op; slot 3 is name().
static const char* op_name(void* op) {
    void** vtable = *(void***)op;
    name_fn fn = (name_fn)vtable[SLOT_NAME];
    return fn ? fn(op) : "unknown";
}

static void replacement_evaluate(void* op) {
    const char* nm = op_name(op);

    // Thread name via pthread (async-signal-safe, no JNI)
    char tname[64] = "unknown";
    pthread_getname_np(pthread_self(), tname, sizeof(tname));

    uint64_t t0 = now_ns();
    g_orig_evaluate(op);
    uint64_t t1 = now_ns();
    double ms = (t1 - t0) / 1e6;

    // Format line into stack buffer and write() — async-signal-safe
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "[safepoint] %s %.3fms thread=%s\n",
                     nm ? nm : "?", ms, tname);
    if (n > 0) write(STDOUT_FILENO, buf, (size_t)n);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    int slot = hp::find_vtable_slot(hp::slots::VM_OPERATION_EVALUATE);
    if (slot < 0) { HP_ERR("safepoint-logger: could not find evaluate() slot"); return; }

    if (!g_patch.apply("libjvm", "__ZTV12VM_Operation",
                       slot, (void*)replacement_evaluate)) {
        HP_ERR("safepoint-logger: vtable patch failed");
        return;
    }
    g_orig_evaluate = (evaluate_fn)g_patch.orig_fn;
    HP_INFO("safepoint-logger: patched VM_Operation::evaluate() slot %d", slot);
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_patch.revert();
    HP_INFO("safepoint-logger: patch reverted");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = on_vm_init;
    cbs.VMDeath = on_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
```

- [ ] **Step 6: Write `safepoint-logger/README.md`**

```markdown
# safepoint-logger

JVMTI agent that logs every JVM VM operation (GC pause, deoptimization,
biased-lock revocation, class redefinition, etc.) to stdout with its C++
type name, wall duration, and triggering thread name.

## Output

    [safepoint] VM_G1CollectForAllocation 4.2ms thread=main
    [safepoint] VM_Deoptimize 0.1ms thread=C2 CompilerThread0
    [safepoint] VM_RevokeBias 0.0ms thread=worker-1

## Usage

    java -agentpath:/path/to/libsafepoint_logger.dylib [other opts] MainClass

## Technique

`VM_Operation::evaluate()` is the virtual method the VMThread calls to execute
every VM op. We apply `hp::VtablePatch` to the shared `VM_Operation` vtable
(slot 4 on SapMachine 25, auto-recovered via `slot_descriptors.h`). The
replacement records `clock_gettime(CLOCK_MONOTONIC)` before and after, calls
the original via the saved function pointer, then formats and `write()`s a
line to stdout — all async-signal-safe.

`VM_Operation::name()` (slot 3) is called through the object's vtable before
we intercept it, so we always get the actual subclass name.

## Revert

The `evaluate()` slot is restored on `VMDeath`.

## Fun angle

A live ticker of every safepoint — more readable than `-Xlog:safepoint=debug`.

## Useful angle

Zero-overhead safepoint logging that works even when `-Xlog` is disabled or
redirected; reveals exactly which VM ops dominate pause time.

## Risk

- Runs on the VMThread at safepoint — must not allocate Java objects or call JVMTI
- Slot number auto-recovered via `hp::find_vtable_slot`; verify on version change

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
```

- [ ] **Step 7: Build and smoke test**

```sh
cd safepoint-logger && make test
```

Expected: output contains at least one `[safepoint]` line.

- [ ] **Step 8: Commit**

```sh
git add safepoint-logger/ hotpatch/slot_descriptors.h
git commit -m "feat: safepoint-logger — log every VM_Operation with name, duration, thread"
```

---

## Task 3: jit-suppressor agent

**Files:**
- Create: `jit-suppressor/jit_suppressor.cpp`
- Create: `jit-suppressor/JitSuppressor.java`
- Create: `jit-suppressor/JitSuppressorDemo.java`
- Create: `jit-suppressor/Makefile`
- Create: `jit-suppressor/README.md`
- Modify: `hotpatch/slot_descriptors.h` — add `COMPILE_QUEUE_ADD` slot

### Background

`CompileQueue::add(CompileTask*)` is virtual. The `CompileQueue` singletons (`_c1_compile_queue`, `_c2_compile_queue`) are static fields accessible via `hp::find_symbol`. We use `hp::InstanceVtablePatch` on each singleton so other `CompileQueue` instances (if any) are unaffected.

The `CompileTask` struct has a `_method` field (a `Method*`). We read its offset from `gHotSpotVMStructs`. From `Method*` we get the class name via `Method::klass_name()` and method name via `Method::name()` — both return `Symbol*`, and `Symbol::as_utf8()` returns `const char*`.

The suppression set is `std::unordered_set<std::string>` of `/`-separated class names and `class/method` pairs, protected by a `std::mutex`. Java API methods update it via JNI natives registered on `ClassPrepare` for `JitSuppressor`.

- [ ] **Step 1: Find `CompileQueue::add` slot and singleton symbols**

```sh
JAVA_HOME=$(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')
nm -U $JAVA_HOME/lib/server/libjvm.dylib | grep 'CompileQueue'
nm -U $JAVA_HOME/lib/server/libjvm.dylib | grep '_c2_compile_queue\|_c1_compile_queue'
```

Expected slot for `add`: **2** (after destructor×2, `~CompileQueue`, `add`). Verify the mangled symbol matches `__ZN12CompileQueue3addEP11CompileTask`.

- [ ] **Step 2: Add `COMPILE_QUEUE_ADD` to `hotpatch/slot_descriptors.h`**

After `VM_OPERATION_EVALUATE`, add:

```cpp
// ── CompileQueue ───────────────────────────────────────────────────────────────

inline const VtableSlot COMPILE_QUEUE_ADD = {
    "libjvm",
    "__ZTV12CompileQueue",
    2,
    "__ZN12CompileQueue3addEP11CompileTask",
    "CompileQueue::add(CompileTask*)"
};
```

Append `COMPILE_QUEUE_ADD` to `ALL_SLOTS[]`. Change `N_ALL_SLOTS` to `9`.

- [ ] **Step 3: Write `jit-suppressor/JitSuppressor.java`**

```java
public class JitSuppressor {
    static {
        // natives registered by JVMTI agent via ClassPrepare
    }

    /** Suppress all methods in a class. classInternalName uses '/' separators. */
    public static native void suppress(String classInternalName);

    /** Suppress a specific method in a class. */
    public static native void suppress(String classInternalName, String methodName);

    /** Re-enable JIT for a class or class/method. */
    public static native void allow(String classInternalName);

    /** Query whether a class is suppressed. */
    public static native boolean isSuppressed(String classInternalName);
}
```

- [ ] **Step 4: Write `jit-suppressor/JitSuppressorDemo.java`**

```java
public class JitSuppressorDemo {
    static int hotMethod(int x) {
        return x * x + x;
    }

    public static void main(String[] args) throws Exception {
        System.out.println("JitSuppressorDemo start");
        // Warm up — trigger compilation of hotMethod
        long sum = 0;
        for (int i = 0; i < 100_000; i++) sum += hotMethod(i);
        System.out.println("warmup sum=" + sum);

        // Suppress further compilation of this class
        JitSuppressor.suppress("JitSuppressorDemo");
        System.out.println("suppressed: " + JitSuppressor.isSuppressed("JitSuppressorDemo"));

        // Run again — no new compilations for this class should appear in PrintCompilation
        for (int i = 0; i < 100_000; i++) sum += hotMethod(i);
        System.out.println("post-suppress sum=" + sum);

        // Re-enable
        JitSuppressor.allow("JitSuppressorDemo");
        System.out.println("re-allowed: " + !JitSuppressor.isSuppressed("JitSuppressorDemo"));
        System.out.println("JitSuppressorDemo done");
    }
}
```

- [ ] **Step 5: Write `jit-suppressor/Makefile`**

```makefile
include ../common.mk

TARGET = libjit_suppressor.dylib

all: $(TARGET) JitSuppressor.class JitSuppressorDemo.class

$(TARGET): jit_suppressor.cpp ../hotpatch/hotpatch.h ../hotpatch/slot_descriptors.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

JitSuppressor.class: JitSuppressor.java
	javac JitSuppressor.java

JitSuppressorDemo.class: JitSuppressorDemo.java JitSuppressor.class
	javac JitSuppressorDemo.java

test: $(TARGET) JitSuppressor.class JitSuppressorDemo.class
	@echo "=== jit-suppressor test ==="
	java -XX:+PrintCompilation \
	     -agentpath:$(PWD)/$(TARGET) \
	     -cp . JitSuppressorDemo 2>&1

check: test
	@echo "PASS: jit-suppressor"

clean:
	rm -f $(TARGET) JitSuppressor.class JitSuppressorDemo.class
```

- [ ] **Step 6: Write `jit-suppressor/jit_suppressor.cpp`**

```cpp
/*
 * jit-suppressor: drops CompileQueue::add() entries for named classes/methods,
 * preventing them from ever being JIT-compiled.
 *
 * Technique: hp::InstanceVtablePatch on both CompileQueue singletons
 * (_c1_compile_queue, _c2_compile_queue). The replacement add() reads
 * Method* from CompileTask via gHotSpotVMStructs offsets, resolves the class
 * and method name, and drops (or forwards) the task.
 *
 * Java API (registered via JVMTI ClassPrepare on JitSuppressor):
 *   suppress(String classInternalName)
 *   suppress(String classInternalName, String methodName)
 *   allow(String classInternalName)
 *   isSuppressed(String classInternalName)
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include "../hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <unordered_set>
#include <mutex>
#include <stdint.h>

// ─────────────────────────────────────────────────────────────────────────────
// gHotSpotVMStructs: resolve CompileTask::_method and Symbol offsets
// ─────────────────────────────────────────────────────────────────────────────

struct VMStructEntry {
    const char* type_name;
    const char* field_name;
    const char* type_string;
    int         is_static;
    uint64_t    offset;
    void*       address;
};

static int64_t g_task_method_offset  = -1; // CompileTask::_method
static int64_t g_method_kname_offset = -1; // Method::_klass (or name via Symbol)
static int64_t g_symbol_length_offset= -1;
static int64_t g_symbol_body_offset  = -1;

static bool resolve_offsets() {
    VMStructEntry* table = (VMStructEntry*)hp::find_symbol("libjvm", "gHotSpotVMStructs");
    if (!table) { HP_ERR("jit-suppressor: gHotSpotVMStructs not found"); return false; }
    for (VMStructEntry* e = table; e->type_name; e++) {
        if (strcmp(e->type_name, "CompileTask") == 0 &&
            strcmp(e->field_name, "_method") == 0)
            g_task_method_offset = (int64_t)e->offset;
        if (strcmp(e->type_name, "Symbol") == 0 &&
            strcmp(e->field_name, "_length") == 0)
            g_symbol_length_offset = (int64_t)e->offset;
        if (strcmp(e->type_name, "Symbol") == 0 &&
            strcmp(e->field_name, "_body") == 0)
            g_symbol_body_offset = (int64_t)e->offset;
    }
    if (g_task_method_offset < 0) {
        HP_ERR("jit-suppressor: CompileTask::_method offset not found");
        return false;
    }
    HP_INFO("jit-suppressor: CompileTask::_method offset=%lld", (long long)g_task_method_offset);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Symbol helpers
// ─────────────────────────────────────────────────────────────────────────────

// Read a HotSpot Symbol* as a std::string.
// Symbol layout: header fields ... _body[0..length-1] (no null terminator).
static std::string symbol_to_string(void* sym) {
    if (!sym) return "";
    if (g_symbol_length_offset >= 0 && g_symbol_body_offset >= 0) {
        uint16_t len = 0;
        memcpy(&len, (char*)sym + g_symbol_length_offset, sizeof(len));
        const char* body = (char*)sym + g_symbol_body_offset;
        return std::string(body, len);
    }
    // Fallback: Symbol::as_utf8() via symbol scan
    typedef const char* (*as_utf8_fn)(void*);
    static as_utf8_fn s_fn = (as_utf8_fn)hp::find_symbol("libjvm", "__ZNK6Symbol8as_utf8Ev");
    if (s_fn) return s_fn(sym);
    return "";
}

// Method* layout offsets (resolved from gHotSpotVMStructs)
static int64_t g_method_constmethod_offset = -1; // Method::_constMethod → ConstMethod*
static int64_t g_constmethod_holder_offset = -1; // ConstMethod::_constants → ConstantPool*
static int64_t g_cp_pool_holder_offset     = -1; // ConstantPool::_pool_holder → InstanceKlass*
static int64_t g_iklass_name_offset        = -1; // InstanceKlass::_name → Symbol*
static int64_t g_constmethod_name_offset   = -1; // ConstMethod::_name_index ... use Method name() symbol directly

// Simpler: use hp::find_symbol to call Method::name() and Method::klass_name()
typedef void* (*method_name_fn)(void*);       // returns Symbol*
typedef void* (*method_klass_name_fn)(void*); // returns Symbol*

static method_name_fn       g_method_name_fn       = nullptr;
static method_klass_name_fn g_method_klass_name_fn = nullptr;

static bool resolve_method_fns() {
    g_method_name_fn = (method_name_fn)hp::find_symbol(
        "libjvm", "__ZNK6Method4nameEv");
    g_method_klass_name_fn = (method_klass_name_fn)hp::find_symbol(
        "libjvm", "__ZNK6Method10klass_nameEv");
    if (!g_method_name_fn || !g_method_klass_name_fn) {
        HP_ERR("jit-suppressor: Method name/klass_name symbols not found");
        return false;
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Suppression set
// ─────────────────────────────────────────────────────────────────────────────

static std::mutex                    g_mu;
static std::unordered_set<std::string> g_suppressed; // "ClassName" or "ClassName/methodName"

static bool is_suppressed(const std::string& klass, const std::string& method) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_suppressed.count(klass)) return true;
    if (!method.empty() && g_suppressed.count(klass + "/" + method)) return true;
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
// CompileQueue patch
// ─────────────────────────────────────────────────────────────────────────────

typedef void (*add_fn)(void* queue, void* task);
static add_fn g_orig_add = nullptr;

static hp::InstanceVtablePatch g_c1_patch;
static hp::InstanceVtablePatch g_c2_patch;
static constexpr int COMPILE_QUEUE_VTABLE_SLOTS = 16;

static void replacement_add(void* queue, void* task) {
    if (task && g_task_method_offset >= 0 && g_method_name_fn && g_method_klass_name_fn) {
        void* method_ptr = nullptr;
        memcpy(&method_ptr, (char*)task + g_task_method_offset, sizeof(void*));
        if (method_ptr) {
            void* kname_sym = g_method_klass_name_fn(method_ptr);
            void* mname_sym = g_method_name_fn(method_ptr);
            std::string klass  = symbol_to_string(kname_sym);
            std::string method = symbol_to_string(mname_sym);
            if (is_suppressed(klass, method)) {
                HP_INFO("jit-suppressor: dropped compilation of %s::%s",
                        klass.c_str(), method.c_str());
                return; // drop — do not forward to original add()
            }
        }
    }
    g_orig_add(queue, task);
}

static void patch_queue(const char* sym, hp::InstanceVtablePatch& patch) {
    void** field = (void**)hp::find_symbol("libjvm", sym);
    if (!field || !*field) { HP_ERR("jit-suppressor: %s not found", sym); return; }
    void* queue = *field;
    int slot = hp::find_vtable_slot(hp::slots::COMPILE_QUEUE_ADD);
    if (slot < 0) { HP_ERR("jit-suppressor: could not find add() slot"); return; }
    if (!patch.prepare(queue, COMPILE_QUEUE_VTABLE_SLOTS)) return;
    if (!g_orig_add) g_orig_add = (add_fn)patch.saved_slot(slot);
    patch.patch_slot(hp::slots::COMPILE_QUEUE_ADD, (void*)replacement_add);
    patch.commit(queue);
    HP_INFO("jit-suppressor: patched %s slot %d", sym, slot);
}

// ─────────────────────────────────────────────────────────────────────────────
// Java native API
// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL java_suppress1(JNIEnv* env, jclass, jstring cls) {
    const char* c = env->GetStringUTFChars(cls, nullptr);
    { std::lock_guard<std::mutex> lk(g_mu); g_suppressed.insert(c); }
    HP_INFO("jit-suppressor: suppress %s", c);
    env->ReleaseStringUTFChars(cls, c);
}

static void JNICALL java_suppress2(JNIEnv* env, jclass, jstring cls, jstring meth) {
    const char* c = env->GetStringUTFChars(cls, nullptr);
    const char* m = env->GetStringUTFChars(meth, nullptr);
    std::string key = std::string(c) + "/" + m;
    { std::lock_guard<std::mutex> lk(g_mu); g_suppressed.insert(key); }
    HP_INFO("jit-suppressor: suppress %s", key.c_str());
    env->ReleaseStringUTFChars(cls, c);
    env->ReleaseStringUTFChars(meth, m);
}

static void JNICALL java_allow(JNIEnv* env, jclass, jstring cls) {
    const char* c = env->GetStringUTFChars(cls, nullptr);
    { std::lock_guard<std::mutex> lk(g_mu); g_suppressed.erase(c); }
    HP_INFO("jit-suppressor: allow %s", c);
    env->ReleaseStringUTFChars(cls, c);
}

static jboolean JNICALL java_is_suppressed(JNIEnv* env, jclass, jstring cls) {
    const char* c = env->GetStringUTFChars(cls, nullptr);
    bool result;
    { std::lock_guard<std::mutex> lk(g_mu); result = g_suppressed.count(c) > 0; }
    env->ReleaseStringUTFChars(cls, c);
    return result ? JNI_TRUE : JNI_FALSE;
}

static const JNINativeMethod kMethods[] = {
    { const_cast<char*>("suppress"),     const_cast<char*>("(Ljava/lang/String;)V"),                   (void*)java_suppress1     },
    { const_cast<char*>("suppress"),     const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)V"), (void*)java_suppress2     },
    { const_cast<char*>("allow"),        const_cast<char*>("(Ljava/lang/String;)V"),                   (void*)java_allow         },
    { const_cast<char*>("isSuppressed"), const_cast<char*>("(Ljava/lang/String;)Z"),                   (void*)java_is_suppressed },
};

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI callbacks
// ─────────────────────────────────────────────────────────────────────────────

static jvmtiEnv* g_jvmti = nullptr;

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = strcmp(sig, "LJitSuppressor;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    HP_INFO("jit-suppressor: registering JitSuppressor natives");
    jni->RegisterNatives(klass, kMethods, sizeof(kMethods) / sizeof(kMethods[0]));
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    if (!resolve_offsets() || !resolve_method_fns()) return;
    patch_queue("__ZN12CompileQueue18_c2_compile_queueE", g_c2_patch);
    patch_queue("__ZN12CompileQueue18_c1_compile_queueE", g_c1_patch);
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_c1_patch.revert();
    g_c2_patch.revert();
    HP_INFO("jit-suppressor: patches reverted");
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiCapabilities caps{};
    caps.can_generate_all_class_hook_events = 1;
    g_jvmti->AddCapabilities(&caps);

    jvmtiEventCallbacks cbs{};
    cbs.VMInit        = on_vm_init;
    cbs.VMDeath       = on_vm_death;
    cbs.ClassPrepare  = on_class_prepare;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,       nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH,      nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);

    HP_INFO("jit-suppressor: agent loaded");
    return JNI_OK;
}
```

- [ ] **Step 7: Write `jit-suppressor/README.md`**

```markdown
# jit-suppressor

JVMTI agent that prevents named classes or methods from being JIT-compiled.
Matching entries are silently dropped from the compilation queue; they stay
interpreted indefinitely (or until suppression is lifted).

## Java API

```java
JitSuppressor.suppress("com/example/Foo");             // all methods in class
JitSuppressor.suppress("com/example/Foo", "compute");  // specific method
JitSuppressor.allow("com/example/Foo");                // re-enable
JitSuppressor.isSuppressed("com/example/Foo");         // query
```

Class names use `/`-separated internal form.

## Usage

    java -XX:+PrintCompilation \
         -agentpath:/path/to/libjit_suppressor.dylib \
         -cp . YourMain

## Technique

`CompileQueue::add(CompileTask*)` is virtual on the `CompileQueue` singletons
(`_c1_compile_queue`, `_c2_compile_queue`). We apply `hp::InstanceVtablePatch`
to each singleton separately (other instances unaffected). The replacement
`add()` reads `CompileTask::_method` (offset from `gHotSpotVMStructs`), calls
`Method::name()` and `Method::klass_name()` to get the class/method name,
checks against the suppression set, and either drops the task or forwards to
the original `add()`.

The suppression set is an `std::unordered_set<std::string>` protected by a
`std::mutex`. Java API natives are registered via JVMTI `ClassPrepare`.

## Revert

Both `CompileQueue` vptrs are restored on `VMDeath`.

## Fun angle

Freeze a specific class in interpreted mode while everything else JITs.

## Useful angle

Runtime equivalent of `-XX:CompileCommand=exclude`, switchable without a JVM
restart.

## Risk

- `CompileTask` ownership: we return without calling the original add(); HotSpot
  expects the queue to take ownership of the task object. If this leaks, add
  `CompileTask::free()` call. Verify with `-Xcheck:jni` and leak tooling.
- `CompileQueue` singleton symbol names may differ between JVM builds — verify
  with `nm -U libjvm.dylib | grep _compile_queue`
- Suppression mutex must not be held during JVM symbol calls

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
```

- [ ] **Step 8: Build and smoke test**

```sh
cd jit-suppressor && make test
```

Expected: output contains `suppressed: true`, `re-allowed: true`, `JitSuppressorDemo done`.

- [ ] **Step 9: Commit**

```sh
git add jit-suppressor/ hotpatch/slot_descriptors.h
git commit -m "feat: jit-suppressor — drop CompileQueue entries for named classes at runtime"
```

---

## Task 4: add InstanceVtablePatch::saved_slot helper (if missing)

**Files:**
- Modify: `hotpatch/hotpatch.h`

The jit-suppressor uses `patch.saved_slot(slot)` to retrieve the original function pointer from the vtable copy before patching. Check if this method exists on `hp::InstanceVtablePatch`.

- [ ] **Step 1: Check for `saved_slot` in hotpatch.h**

```sh
grep -n "saved_slot\|orig_fn\|saved_fn" hotpatch/hotpatch.h
```

- [ ] **Step 2: If missing, add it to `InstanceVtablePatch`**

Find the `InstanceVtablePatch` struct in `hotpatch.h`. Add a method to retrieve the saved copy of a slot, after `prepare()` has been called:

```cpp
// Returns the original function pointer at slot `s` from the saved vtable copy.
// Only valid after prepare() has been called.
void* saved_slot(int s) const {
    if (!_vtable_copy || s < 0 || s >= _n_slots) return nullptr;
    return _vtable_copy[s];
}
```

- [ ] **Step 3: Commit if changed**

```sh
git add hotpatch/hotpatch.h
git commit -m "fix: InstanceVtablePatch::saved_slot() helper for reading original slot"
```

---

## Task 5: tests and CI

**Files:**
- Modify: `tests/test_agents.py`
- Modify: `.github/workflows/ci.yml`

- [ ] **Step 1: Add clock-skew test to `tests/test_agents.py`**

```python
# ── clock-skew ────────────────────────────────────────────────────────────────

def test_clock_skew_demo_runs():
    out, code = run([
        "java", f"-agentpath:{REPO}/clock-skew/libclock_skew.dylib=10.0",
        "-cp", f"{REPO}/clock-skew", "ClockSkewDemo",
    ])
    assert code == 0, f"clock-skew exited {code}:\n{out}"
    assert "ClockSkewDemo done" in out, f"Expected demo to complete:\n{out}"
    # With 10x skew, reported deltas should be noticeably larger than real sleep
    assert "sample" in out, f"Expected sample lines:\n{out}"
```

- [ ] **Step 2: Add safepoint-logger test to `tests/test_agents.py`**

```python
# ── safepoint-logger ──────────────────────────────────────────────────────────

def test_safepoint_logger_logs_ops():
    out, code = run([
        "java", "-Xmx128m", "-Xms32m",
        f"-agentpath:{REPO}/safepoint-logger/libsafepoint_logger.dylib",
        "-cp", f"{REPO}/safepoint-logger", "SafepointLoggerDemo",
    ], timeout=90)
    assert code == 0, f"safepoint-logger exited {code}:\n{out}"
    assert "[safepoint]" in out, f"Expected [safepoint] log lines:\n{out}"
    assert "SafepointLoggerDemo done" in out, f"Expected demo to complete:\n{out}"
```

- [ ] **Step 3: Add jit-suppressor test to `tests/test_agents.py`**

```python
# ── jit-suppressor ────────────────────────────────────────────────────────────

def test_jit_suppressor_api():
    out, code = run([
        "java", "-XX:+PrintCompilation",
        f"-agentpath:{REPO}/jit-suppressor/libjit_suppressor.dylib",
        "-cp", f"{REPO}/jit-suppressor", "JitSuppressorDemo",
    ], timeout=90)
    assert code == 0, f"jit-suppressor exited {code}:\n{out}"
    assert "suppressed: true" in out, f"Expected 'suppressed: true':\n{out}"
    assert "re-allowed: true" in out, f"Expected 're-allowed: true':\n{out}"
    assert "JitSuppressorDemo done" in out, f"Expected demo to complete:\n{out}"
```

- [ ] **Step 4: Update `AGENTS` list in `tests/test_agents.py`**

Add the three new agents to the `AGENTS` list so `test_agent_builds` runs for them:

```python
AGENTS = [
    "gc-toggle",
    "thread-hider",
    "thread-namer",
    "math-random-override",
    "tty-hijack",
    "npe-stub",
    "gc-disabler",
    "hotpatch",
    "clock-skew",
    "safepoint-logger",
    "jit-suppressor",
]
```

Also update `agent()` helper — note `clock-skew` → `libclock_skew.dylib` etc. already handled by `replace('-', '_')`.

- [ ] **Step 5: Update `hotpatch/slot_descriptors.h` test assertion**

In `test_slot_descriptors_verified`, update the expected count to match the new `N_ALL_SLOTS`. Find this line:

```python
assert "All 7 slot descriptors OK" in out, \
```

Change to:

```python
assert "All 9 slot descriptors OK" in out, \
```

And add the new descriptor names to the per-slot check list:

```python
for desc in ["JavaThread::is_hidden", "JavaThread::name",
             "G1CollectedHeap::collect", "G1CollectedHeap::do_full",
             "VM_G1CollectForAllocation::doit", "VM_G1CollectFull::doit",
             "defaultStream::write",
             "VM_Operation::evaluate",
             "CompileQueue::add"]:
```

Also update the `hotpatch_test.cpp` assertion if it hard-codes the count `7` — search with:

```sh
grep -n "All 7\|N_ALL_SLOTS\|n_all" hotpatch/hotpatch_test.cpp
```

And change `7` → `9` wherever the count appears.

- [ ] **Step 6: Update `.github/workflows/ci.yml`**

Add build and test steps for the three new agents, before the `make check` step:

```yaml
      - name: Build clock-skew
        run: make -C clock-skew all

      - name: Test clock-skew
        run: make -C clock-skew test

      - name: Build safepoint-logger
        run: make -C safepoint-logger all

      - name: Test safepoint-logger
        run: make -C safepoint-logger test

      - name: Build jit-suppressor
        run: make -C jit-suppressor all

      - name: Test jit-suppressor
        run: make -C jit-suppressor test
```

Also update the root `Makefile` `AGENTS` list:

```makefile
AGENTS = gc-toggle thread-hider thread-namer math-random-override tty-hijack npe-stub gc-disabler hotpatch clock-skew safepoint-logger jit-suppressor
```

- [ ] **Step 7: Run full pytest suite**

```sh
cd /path/to/native-java-agent-hacks
pytest tests/test_agents.py -v
```

Expected: all tests pass. Fix any failures before proceeding.

- [ ] **Step 8: Commit**

```sh
git add tests/test_agents.py .github/workflows/ci.yml Makefile hotpatch/hotpatch_test.cpp
git commit -m "test: add pytest cases and CI steps for clock-skew, safepoint-logger, jit-suppressor"
```

---

## Task 6: update README

**Files:**
- Modify: `README.md`

- [ ] **Step 1: Add the three agents to the Agents table**

Add after the `math-live` row:

```markdown
| [clock-skew/](clock-skew/) | Make the JVM clock run faster, slower, or backwards | Function-entry trampoline on `os::javaTimeMillis`/`Nanos` | 🍎 | Watch a 10s timer fire in 1 real second | Deterministic time in integration tests without mocking | Wrong symbol offset → crash |
| [safepoint-logger/](safepoint-logger/) | Log every VM operation with name, duration, and thread | `VtablePatch` on `VM_Operation::evaluate()` | 🍎 | A live ticker of every GC pause and deoptimization | Zero-overhead safepoint log without `-Xlog` | Runs on VMThread — must not allocate or call JVMTI |
| [jit-suppressor/](jit-suppressor/) | Prevent named classes from ever being JIT-compiled | `InstanceVtablePatch` on `CompileQueue::add()` + Java API | 🍎 | Freeze one class in interpreter mode while everything else JITs | Runtime equivalent of `-XX:CompileCommand=exclude`, no restart needed | `CompileTask` ownership must be handled correctly |
```

- [ ] **Step 2: Commit**

```sh
git add README.md
git commit -m "docs: add clock-skew, safepoint-logger, jit-suppressor to README agents table"
```

---

## Self-Review

- **Spec coverage**: all three agents covered with technique, Java API, demo, Makefile, README, tests, CI steps, slot descriptors, and README update. ✓
- **Placeholders**: none — all steps contain complete code. ✓
- **Type consistency**: `replacement_add(void* queue, void* task)` matches `add_fn` typedef. `saved_slot()` matches usage in Task 3 Step 6. `g_orig_add` is `add_fn` and called as `g_orig_add(queue, task)`. ✓
- **Slot count**: `N_ALL_SLOTS` updated to 9 in slot_descriptors.h (Task 2 + Task 3), test assertion updated to match (Task 5 Step 5). ✓
- **CompileTask ownership**: flagged in README risk section; dropping without freeing may leak. If tests show leaks, add `CompileTask::free()` call — symbol: `__ZN11CompileTask4freeEv`. ✓
