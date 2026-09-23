# New Hacks Design — clock-skew, safepoint-logger, jit-suppressor

Date: 2026-09-05
Status: Approved

---

## Overview

Three new JVMTI agents following the existing repo conventions (common.mk, inline slot definitions, VMDeath revert, sanctioned techniques only).

---

## 1. clock-skew

### What it does

Patches `os::javaTimeMillis()` and `os::javaTimeNanos()` in `libjvm.dylib` so that all time reads are multiplied by a configurable factor. A multiplier of `2.0` makes the JVM think time passes twice as fast; `0.5` makes it half-speed; `-1.0` makes it run backwards from a fixed anchor.

### Configuration

Agent option at startup only:

```
-agentpath:libclock_skew.dylib=2.0
```

Default multiplier: `1.0` (no-op). Negative values anchor to the agent-load timestamp and count down.

### Technique

`os::javaTimeMillis` and `os::javaTimeNanos` are non-virtual free functions exported from `libjvm.dylib`. We locate them via `hp::find_symbol`, then overwrite the first instructions with a trampoline to our replacement using `hp::make_writable` + `vm_protect`. The replacement:

1. Calls `clock_gettime(CLOCK_MONOTONIC)` directly (bypasses the original)
2. Applies `(now - anchor) * multiplier + anchor` to preserve relative deltas
3. Returns the scaled value

The anchor is set to the real time at `VMInit`.

### Revert

On `VMDeath`, restore the original bytes at both patched addresses.

### Demo class

`ClockSkewDemo.java` — prints `System.currentTimeMillis()` in a loop, showing the skewed rate. Also schedules a `ScheduledExecutorService` task at 1s intervals to demonstrate that timer internals are affected.

### Files

```
clock-skew/
  clock_skew.cpp
  ClockSkewDemo.java
  Makefile
  README.md
```

### Fun angle

Run a scheduled job at "10× speed" — watch a 10-second `ScheduledFuture` fire in 1 real second.

### Useful angle

Deterministic time in integration tests without mocking `Clock` — the whole JVM including third-party timers is affected.

### Risk

- JVM internals that read real wall time for GC heuristics may behave unexpectedly at extreme multipliers
- `System.nanoTime()` and `currentTimeMillis` share the underlying call; both are patched together
- Function-level patching (overwriting bytes) is more fragile than vtable patching — wrong offset = instant crash

---

## 2. safepoint-logger

### What it does

Logs every VM operation (GC pause, deoptimization, biased-lock revocation, etc.) to stdout as it executes, with the C++ op class name, wall duration, and triggering thread name.

### Output format

```
[safepoint] VM_G1CollectForAllocation 4.2ms thread=main
[safepoint] VM_Deoptimize 0.1ms thread=C2 CompilerThread0
[safepoint] VM_RevokeBias 0.0ms thread=worker-1
```

### Technique

`VM_Operation::evaluate()` is the virtual method the VMThread calls for every op. We patch slot N of the `VM_Operation` vtable (verified via the slot definitions) using `hp::VtablePatch`. The replacement:

1. Records `clock_gettime(CLOCK_MONOTONIC)` before
2. Calls the original `evaluate()` via the saved pointer
3. Records time after
4. Prints `[safepoint] <doit_name()> <ms>ms thread=<name>` to stdout using async-signal-safe `snprintf` into a stack buffer + `write(1, ...)`

`VM_Operation::name()` (also virtual) returns the human-readable C++ class name — called before patching the evaluate slot so it uses the original dispatch.

### Revert

On `VMDeath`, revert the `evaluate` slot via `.revert()`.

### Demo class

`SafepointLoggerDemo.java` — allocates aggressively to trigger GC ops, calls `System.gc()` explicitly, and loads classes to trigger deoptimizations, so the log fills up quickly.

### Files

```
safepoint-logger/
  safepoint_logger.cpp
  SafepointLoggerDemo.java
  Makefile
  README.md
```

### Fun angle

A live ticker of every safepoint the JVM takes — more readable than `-Xlog:safepoint=debug`.

### Useful angle

Zero-overhead safepoint logging that works even when `-Xlog` is redirected or suppressed; shows exactly which VM ops are dominating pause time.

### Risk

- `evaluate()` runs on the VMThread under safepoint — must not allocate or call back into Java
- Slot number for `VM_Operation::evaluate` must be verified against SapMachine 25; auto-recovered by `hp::find_vtable_slot` at load time
- `write(1, ...)` is async-signal-safe; `printf` is not and must not be used

---

## 3. jit-suppressor

### What it does

Exposes a Java API to prevent named classes or methods from being JIT-compiled. Matching methods are silently dropped from the compilation queue; they stay interpreted forever (or until suppression is lifted).

### Java API

```java
JitSuppressor.suppress("java/lang/String");          // all methods in class
JitSuppressor.suppress("java/lang/String", "indexOf"); // specific method
JitSuppressor.allow("java/lang/String");             // re-enable compilation
JitSuppressor.isSuppressed("java/lang/String");      // query
```

Class names use `/`-separated internal form. Suppression is additive; `allow` removes an entry.

### Technique

`CompileQueue::add(CompileTask*)` is a virtual method on the compilation queue object. We locate the `CompileQueue` singleton via `hp::find_symbol("libjvm", "_ZN12CompileQueue...")`, then apply `hp::InstanceVtablePatch` to swap its vptr. The replacement `add`:

1. Extracts the `Method*` from the `CompileTask` via the known struct offset (read from `gHotSpotVMStructs`)
2. Resolves the class and method name from the `Method*`
3. Checks against the suppression set (an `std::unordered_set<std::string>` protected by a `std::mutex`)
4. If suppressed: drops the task (frees it or no-ops — needs investigation into task ownership)
5. Otherwise: calls the original `add` via the saved vptr

The Java API native methods update the suppression set under the mutex.

### Revert

On `VMDeath`, revert the `CompileQueue` vptr via `.revert()`.

### Demo class

`JitSuppressorDemo.java` — runs a hot loop to trigger JIT compilation, then calls `JitSuppressor.suppress(...)` mid-run and confirms (via `-XX:+PrintCompilation` output) that no further compilations occur for the suppressed class.

### Files

```
jit-suppressor/
  jit_suppressor.cpp
  JitSuppressor.java
  Makefile
  README.md
```

### Fun angle

Freeze a specific class in interpreted mode while the rest of the JVM JITs freely — useful for observing interpreter vs JIT behavior on a single class.

### Useful angle

Same idea as `-XX:CompileCommand=exclude` but switchable at runtime via Java code, no JVM restart needed.

### Risk

- `CompileTask` ownership/lifetime rules must be respected — dropping a task without freeing it leaks memory; freeing a task the queue still owns is a use-after-free. Needs careful review of HotSpot task lifecycle.
- The `CompileQueue` singleton address and `CompileTask` struct offsets must be resolved via `gHotSpotVMStructs` — no hard-coded values
- Suppression set mutex must never be held while calling into JVM internals (deadlock risk)

---

## Shared constraints (all three)

- All use `common.mk`
- C++17, Clang++, `-O1 -Wall`
- All targets: `all`, `test`, `check`, `clean`
- `check` prints `PASS: <agent-name>` on success
- All patches reverted in `VMDeath` callback
- Slot numbers in the slot definitions; no bare integer literals
- No `RedefineClasses`, no JVMTI debugger API
- No hard-coded struct offsets — `gHotSpotVMStructs` for all field reads
- Behavioural tests added to `tests/test_agents.py`
