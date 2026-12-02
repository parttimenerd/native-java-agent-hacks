# gc-toggle

JVMTI agent that lets you suppress and re-enable G1GC pauses at runtime from
Java code, via a runtime Java API.

## What it does

Exposes three static native methods on `GcToggle`:

```java
GcToggle.disable()    // suppress all G1 GC cycles; returns previous state
GcToggle.enable()     // resume GC; returns previous state
GcToggle.isDisabled() // query current suppression state
```

While disabled, every G1 VM operation that would trigger a pause (`young GC`,
`concurrent mark`, `remark`, `cleanup`, `full GC`, `System.gc()`) is silently
dropped. Allocation continues until heap regions are exhausted; at that point
the next allocation attempt surfaces as `OutOfMemoryError`.

Typical use case: disable GC for a latency-sensitive section, re-enable
afterwards to let the accumulated garbage be collected.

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

Suppressing only the allocation-triggered path is not enough: `gc-toggle`
suppresses concurrent marking and its associated pauses too, giving complete
suppression of the entire GC pipeline while enabled.

## Build

```sh
make        # builds libgc_toggle.dylib + GcToggle.class
```

## Run

```sh
java -Xmx2g -Xms64m \
     -Xlog:gc*:stdout:time \
     -agentpath:$PWD/libgc_toggle.dylib \
     -cp . GcToggle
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
via the agent's `suppressedCount()`/`forwardedCount()` counters: it fails with
`DEMO-FAIL` if any GC is forwarded while disabled, if nothing was suppressed,
or if `System.gc()` is still swallowed after `enable()`.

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
