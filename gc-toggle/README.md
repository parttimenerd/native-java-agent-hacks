# gc-toggle

JVMTI agent that lets you suppress and re-enable G1GC pauses at runtime from
Java code, via a runtime Java API.

## What it does

Exposes five static native methods on `GcToggle`:

```java
GcToggle.disable()         // suppress all G1 GC pauses; returns previous disabled-state
GcToggle.enable()          // resume GC; returns previous disabled-state
GcToggle.isDisabled()      // returns true when GC is currently suppressed
GcToggle.suppressedCount() // GC attempts swallowed by the agent so far
GcToggle.forwardedCount()  // GC attempts forwarded to the real JVM so far
```

While disabled, the stop-the-world collection ops (`young GC`, `full GC`,
`System.gc()`) are silently dropped. The concurrent-cycle ops
(`VM_G1TryInitiateConcMark`, `VM_G1PauseConcurrent`, and the `remark`/`cleanup`
pauses that drive it) are always forwarded — G1 needs the cycle to complete
regardless of pause suppression; dropping it spins G1 under allocation pressure
or leaves marking half-done.

Allocation continues until heap regions are exhausted; at that point the next
allocation attempt surfaces as `OutOfMemoryError`.

Typical use: disable GC for a latency-sensitive section, re-enable afterwards
to let the accumulated garbage be collected.

## Technique

Vtable surgery gated by an atomic flag:

| Object | Patch type | Slots patched |
|---|---|---|
| `G1CollectedHeap` (heap singleton) | per-instance copy-on-write | 23 (`collect`), 24 (`do_full_collection`) |
| `VM_G1CollectForAllocation` | in-place via `vm_protect` | 0 (`doit`) |
| `VM_G1CollectFull` | in-place via `vm_protect` | 0 (`doit`) |
| `VM_G1TryInitiateConcMark` | in-place via `vm_protect` | 0 (`doit`) |
| `VM_G1PauseConcurrent` | in-place via `vm_protect` | 0 (`doit`) |
| `VM_G1PauseRemark` | in-place via `vm_protect` | 0 (`doit`) |
| `VM_G1PauseCleanup` | in-place via `vm_protect` | 0 (`doit`) |

All replacement `doit()` functions check `g_gc_disabled` atomically. When
disabled they skip the GC work and return immediately (or call
`attempt_allocation_at_safepoint` directly for the allocation-triggered path).

The `GcToggle` native methods simply read/write `g_gc_disabled` and return the
previous value.

### Why multiple vtable slots?

Suppressing only the allocation-triggered path is not enough — explicit
`System.gc()` and full compaction are independent dispatch paths. The
concurrent-cycle ops (`VM_G1TryInitiateConcMark`, `VM_G1PauseConcurrent`, and
the remark/cleanup pauses, whose `doit()` is inherited from
`VM_G1PauseConcurrent` on JDK 26+) are patched only so the agent can observe
them in `forwardedCount()`; they are **always forwarded** to the real
implementation. G1 needs the concurrent cycle to complete even while
stop-the-world GC pauses are suppressed — dropping remark/cleanup leaves a
marking cycle half-done and trips an internal invariant.

### What is and is not suppressed

| VM operation | While disabled |
|---|---|
| `VM_G1CollectForAllocation` (young GC) | suppressed — fallback region alloc attempted |
| `VM_G1CollectFull` (full GC) | suppressed |
| `G1CollectedHeap::collect` (`System.gc()`) | suppressed |
| `G1CollectedHeap::do_full_collection` | suppressed |
| `VM_G1TryInitiateConcMark` | **always forwarded** |
| `VM_G1PauseConcurrent` | **always forwarded** |
| `VM_G1PauseRemark` | **always forwarded** (concurrent-cycle pause) |
| `VM_G1PauseCleanup` | **always forwarded** (concurrent-cycle pause) |

## Options

Options are passed via `-agentpath:...=<options>` or the `jcmd JVMTI.agent_load`
argument string as a single keyword.

| Option | Meaning |
|---|---|
| _(none)_ | Info-level logging: lifecycle messages only |
| `verbose` | Print every suppressed/forwarded GC call to stderr |
| `quiet` | Suppress all agent output including errors |
| `trace` | Trace-level logging (very verbose) |

## Build

```sh
make        # builds libgc_toggle.{dylib,so} + GcToggle.class
```

## Run

```sh
java -Xmx2g -Xms64m \
     -Xlog:gc*:stdout:time \
     -agentpath:$PWD/libgc_toggle.dylib \
     -cp . GcToggle
```

## Attach at startup

The agent must be loaded at JVM startup; dynamic attach (`jcmd JVMTI.agent_load`)
is not supported because vtable patches require the `VMInit` safepoint to find the
live G1 heap object before any GC activity has started.

```sh
java -agentpath:/abs/path/libgc_toggle.{dylib,so}=quiet \
     -cp . MyApp
```

## Using the Java API

```java
// Suppress GC during a latency-sensitive section
GcToggle.disable();
try {
    // ... allocate freely, no GC pauses will fire ...
} finally {
    GcToggle.enable();  // restore GC; pending collections run on next trigger
}

// Query state from monitoring threads
if (GcToggle.isDisabled()) {
    long suppressed = GcToggle.suppressedCount();
    long forwarded  = GcToggle.forwardedCount();
    System.out.printf("GC suppressed=%d forwarded=%d%n", suppressed, forwarded);
}
```

Expected output:

```
GC disabled: false
GC disabled: true
Allocated 100 MB, GC disabled: true
Allocated 200 MB, GC disabled: true
Allocated 300 MB, GC disabled: true
GC attempts suppressed while disabled: N (forwarded: 0 — correct)
GC re-enabled. Running GC now...
Done. GC ran successfully. (N GC attempt(s) forwarded after re-enable)
```

No `[gc]` log lines should appear while GC is disabled. The demo self-verifies
via `suppressedCount()`/`forwardedCount()`: it fails with `DEMO-FAIL` if any
GC is forwarded while disabled (excluding concurrent phases), if nothing was
suppressed, or if `System.gc()` is still swallowed after `enable()`.

## Test

```sh
make test
```

Runs the demo; the demo itself asserts the suppress-then-restore semantics and
exits non-zero on any violation.

## Benchmark

```sh
make bench   # -Xmx14g, measures raw allocation throughput with GC off
```

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
G1CollectedHeap vtable slots 23/24 = `collect`/`do_full_collection`.
Slot numbers are version-specific — check with `lldb` if the JVM version differs.

## Troubleshooting

**`nothing was suppressed` / `DEMO-FAIL: no GC attempts were suppressed`**  
The vtable patches did not install. Run with `verbose` to see which patches
failed. The agent logs `gc-toggle: one or more patches failed` on stderr.
Check that the JVM is G1GC (`-XX:+UseG1GC` is the default on JDK 9+) and that
the JVM binary matches a supported version (SapMachine / OpenJDK 25).

**`GcToggle` class not found when calling `disable()` / `enable()`**  
The `GcToggle` native methods are registered lazily when the class is loaded via
`ClassPrepare`. If the class is loaded before the agent (or the agent was loaded
after the class already prepared), the native registration will not trigger.
Load the agent at JVM startup with `-agentpath:...`, not via dynamic attach.

**JVM exits with OOM instead of running GC after `enable()`**  
GC suppression accumulated so much garbage that the heap is entirely exhausted
before `enable()` is called. `GcToggle.enable()` does not trigger an immediate
GC — subsequent allocations trigger the first post-enable GC. If the heap is
already full at `enable()`, the next allocation fails with OOM. Use a larger
`-Xmx` or call `enable()` before exhausting the heap.

**`attempt_allocation_at_safepoint` not found (warnings in `verbose` mode)**  
The allocation-triggered GC path (`VM_G1CollectForAllocation::doit()`) may
forward to the real GC instead of satisfying the allocation directly. The agent
still suppresses `System.gc()` and explicit full GCs; only the region-allocation
fallback is unavailable. This is a cosmetic degradation, not a failure.

## Constraints and limitations

- G1GC only. ZGC, Shenandoah, Parallel, and Serial GC are not supported.
- The vtable slot numbers (`collect=23`, `do_full_collection=24`) are version-
  specific. The agent uses `hp::find_vtable_slot` to auto-recover if the slot
  has moved, but new JDK versions may require re-verification.
- Concurrent phases (`VM_G1TryInitiateConcMark`, `VM_G1PauseConcurrent`) are
  always forwarded even when GC is "disabled" to prevent a G1 spin-loop.
- This is research code — not intended for production use.
