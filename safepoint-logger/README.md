# safepoint-logger

A JVMTI agent that logs every JVM VM operation (safepoint) with its name,
duration in milliseconds, and the thread that triggered it — and prints a
per-op wall-clock pause dashboard (count / total / max) at VM shutdown.

## Output

Per-event lines as they happen:

```
[safepoint] G1CollectForAllocation 0.380ms thread=(unnamed)
[safepoint] GC 0.969ms thread=Java: VM Thread
[safepoint] G1CollectFull 1.005ms thread=(unnamed)
[safepoint] FindDeadlocks 0.011ms thread=Java: Signal Dispatcher
```

Per-event lines go to stdout, the summary to stderr. The duration is
wall-clock from `doit_prologue` to `doit_epilogue` on the *requesting* thread
(the thread that asked for the operation; the launcher's main thread has no
OS-level name and shows as `(unnamed)`), so it includes the time to reach the
safepoint. Unnamed `GC` lines come from the JVMTI GC events (see Fallback).
Thread names are the OS-level names (read without calling into the JVM); Linux
truncates them to 15 characters, e.g. `Signal Dispatch` (JDK 27 shortens
them in the middle instead: `Signal ..atcher`).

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
collections, **`VM_Operation`** for concurrent-cycle ops, or **the class
itself** for ops that override the hooks, i.e. `VM_PrintThreads`,
`VM_ThreadDump`, `VM_HeapDumper`) is probed per hook and per class at load
time — the wrong anchor ships silently (those three used to be skipped because
their slots hold their own overrides, so SIGQUIT thread dumps and
`GC.heap_dump` were never logged). A reverse map
(vtable → originals), published before each slot is patched and never
cleared, lets the replacement always call the family-correct implementation.

The replacement functions:
1. Read `op->name()` from the op object's own vtable (slot index resolved at
   load time via `find_vtable_slot`, never hardcoded).
2. Record start/end via `clock_gettime(CLOCK_MONOTONIC)` (TLS-paired).
3. Call the family-correct original through the reverse map.
4. Write the line with `write(2)` (async-signal-safe).
5. Revert every patch on `VMDeath` and agent unload/removal.

**Fallback:** JVMTI `GarbageCollectionStart`/`GarbageCollectionFinish`
events are always enabled and emit unnamed `[safepoint] GC` lines. If no
concrete vtable can be patched (unknown JDK build) these are the only output;
on patched runs a GC appears twice — once named (vtable hook), once as `GC`.

## Usage

```sh
make -C safepoint-logger                     # build/libsafepoint_logger.{so,dylib}
java -agentpath:$PWD/safepoint-logger/build/libsafepoint_logger.so -jar app.jar
make -C safepoint-logger demo                # run SafepointLoggerDemo
make -C safepoint-logger check               # → PASS: safepoint-logger
```

Options: `quiet` / `verbose` (the agent's own `[hotpatch]` messages only).
Behavioural tests: `tests/agents/test_safepoint_logger.py` (line format,
summary consistency, G1/Serial/Parallel/ZGC op names, SIGQUIT, revert).

## Limitations

- Only VM operations whose class (or an anchor base class: `VM_GC_Operation`,
  `VM_ZOperation`, `VM_Operation`) can be matched by symbol name are hooked.
  On JDK 27 identical code folding merges some empty overrides, so a few
  classes are skipped (e.g. `VM_G1PauseRemark`, `VM_G1PauseCleanup`,
  `VM_FindDeadlocks`); run with `verbose` to see which.
- Thread names are OS-level names, read without calling into the JVM (Linux
  truncates them to 15 characters).
- The duration is measured on the requesting thread from `doit_prologue` to
  `doit_epilogue`, so it includes time-to-safepoint.

## Verified on

- SapMachine / OpenJDK 25 · aarch64 · macOS Sequoia (also SapMachine 26)
- SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
