# safepoint-logger

A JVMTI agent that logs every JVM VM operation (safepoint) with its name,
duration in milliseconds, and the thread that triggered it — and prints a
per-op wall-clock pause dashboard (count / total / max) at VM shutdown.

## Output

Per-event lines as they happen:

```
[safepoint] G1TryInitiateConcMark 0.304ms thread=Java: VM Thread
[safepoint] G1CollectForAllocation 0.208ms thread=Java: VM Thread
[safepoint] G1CollectFull 0.761ms thread=Java: VM Thread
```

Aggregated dashboard at `VMDeath` (one row per distinct op name):

```
[safepoint-summary] per-op wall-clock pauses (count, total, max):
[safepoint-summary] G1CollectFull                       count=460 total=1531.588ms max=4.726ms
[safepoint-summary] G1CollectForAllocation              count=12  total=2.410ms   max=0.311ms
```

The dashboard is a fixed 64-entry, lock-free table keyed by the `const char*`
that `VM_Operation::name()` returns. On HotSpot those pointers index the static
`VM_Operation::_names[]` table, so they are stable for the life of the process
and pointer identity is a valid bucket key. The name text is copied exactly
once per bucket at claim time; per-event updates are pure atomics (no malloc,
no JVM calls — rule 8 clean). Ops beyond 64 fold into an `(unbucketed)` counter.

## Technique

The `doit_prologue()` / `doit_epilogue()` slots of **concrete VM op vtables**
are patched in place — for every collector family:

- **G1**: `VM_G1CollectForAllocation`, `VM_G1CollectFull`,
  `VM_G1TryInitiateConcMark`, `VM_G1PauseConcurrent`, `VM_G1PauseRemark`,
  `VM_G1PauseCleanup`
- **Serial**: `VM_SerialGCCollect`, `VM_SerialCollectForAllocation`
- **Parallel**: `VM_ParallelGCCollect`, `VM_ParallelCollectForAllocation`
- **Generic GC**: `VM_CollectForAllocation`, `VM_CollectForMetadataAllocation`
- **ZGC safepoint phases**: `VM_ZMarkStartYoung(+YoungAndOld)`,
  `VM_ZMarkEndYoung/Old`, `VM_ZRelocateStartYoung/Old`,
  `VM_ZMarkFlushOperation`, `VM_ZVerifyOld`
- **Dump ops**: `VM_ThreadDump`, `VM_PrintThreads`, `VM_FindDeadlocks`,
  `VM_HeapDumper`

Why concrete vtables, not the `VM_Operation` base vtable? Virtual dispatch
always goes through the concrete subclass table, and those tables hold their
own copies of inherited slots — a base-table patch would never intercept a
single call. The implementation-class anchor (**`VM_GC_Operation`** for real
collections, **`VM_Operation`** for concurrent-cycle and dump ops) is probed
per class at load time — the wrong anchor ships silently. A reverse map
(vtable → originals) lets the replacement call the family-correct
implementation.

The replacement functions:
1. Read `op->name()` from the op object's own vtable (slot index resolved at
   load time via `find_vtable_slot`, never hardcoded).
2. Record start/end via `clock_gettime(CLOCK_MONOTONIC)` (TLS-paired).
3. Call the family-correct original through the reverse map.
4. Write the line with `write(2)` (async-signal-safe).
5. Revert every patch on `VMDeath` and agent unload/removal.

**Fallback:** if no concrete vtable can be patched (unknown JDK build), the
agent degrades to JVMTI `GarbageCollectionStart`/`GarbageCollectionFinish`
events, emitting unnamed `[safepoint] GC` lines. On patched runs a GC op may
appear twice — once named (vtable hook), once as `GC` (JVMTI event).

## Build

```sh
make all
```

## Test

```sh
make test
```

Expected output includes `[safepoint]` lines for G1 GC operations and
`SafepointLoggerDemo done`.

## Platform

SapMachine / OpenJDK 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
