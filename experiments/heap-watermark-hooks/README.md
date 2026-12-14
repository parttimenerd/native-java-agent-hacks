# heap-watermark-hooks

A JVMTI agent that lets Java applications register callbacks that fire when
heap usage crosses a configurable watermark after a GC.

## What it does

After every GC the agent reads the heap's `used()` and `capacity()` and calls
back into Java for any registered hook whose threshold has been crossed and
whose cooldown has elapsed.  Each hook independently controls:

- **threshold** — fraction of the *committed* heap measured right after a GC
  (e.g. `0.80` = 80 % of `used()/capacity()`). Note the denominator is the
  committed size, **not** `-Xmx`: with a small `-Xms` relative to `-Xmx`,
  high thresholds can fire at a small fraction of max heap while the GC has
  not yet grown its committed regions. Pin `-Xms=-Xmx` if you want committed
  and max to coincide. The `Listener` variant also receives the committed
  capacity, so the reported `pct`/`capBytes` are always consistent.
- **fullGcFirst** — optionally trigger a full GC and re-check before firing
  (G1 only; under other collectors, or when the triggering GC was already a
  full GC, the hook fires without the extra collection)
- **cooldown** — minimum seconds between consecutive firings (default: 60 s)

## Java API

```java
// Drop a cache when heap is above 80%, at most every 60 s
HeapWatermark.onHeapAbove(0.80).run(() -> cache.clear());

// Full-GC confirmation before firing, 30-second cooldown
HeapWatermark.onHeapAbove(0.90)
    .doFullGcFirst()
    .cooldown(30)
    .run(() -> dumpHeap());

// Listener variant — receives heap stats
HookToken tok = HeapWatermark.onHeapAbove(0.75)
    .call((pct, usedBytes, capBytes) ->
        log.warn("Heap {}% used ({} / {} MB)", pct, usedBytes >> 20, capBytes >> 20));

// Cancel a hook
tok.cancel();
```

The API jar is auto-added to the bootstrap classpath by the agent, so
`HeapWatermark` is accessible regardless of the application classloader. The
agent looks for `heap-watermark-hooks-api.jar` in the directory that holds the
agent library; `make all` puts both into `build/`. Compile your application
against `build/heap-watermark-hooks-api.jar`, run it with only the agent:

```sh
java -agentpath:$PWD/build/libheap_watermark_hooks.dylib -cp app.jar MyApp
```

Agent options: none besides the shared log-level keywords (`verbose`,
`debug`, `quiet`, …).

## Supported GCs

All four HotSpot GC families are covered via per-family vtable patches:

| GC | Vtable targets | Notes |
|---|---|---|
| G1 (default) | 7 vtables | `VM_GC_Operation::doit_epilogue` at slot 2 |
| Serial | 2 vtables | Same orig as G1 |
| Parallel | 4 vtables | Same orig as G1 |
| ZGC | 6 vtables | `VM_ZOperation::doit_epilogue` at slot 2 |
| Shenandoah | 9 vtables | Two origs: `VM_ShenandoahOperation` + `VM_ShenandoahReferenceOperation` |

Symbols absent in a given JVM build are silently skipped; the agent aborts
only if **zero** patches succeed.

## Technique

**Hook point:** `VM_GC_Operation::doit_epilogue()` — fires on the VMThread
after every GC while the `Heap_lock` is still held and heap state is stable.

The agent patches 28 vtable slots (one per concrete GC operation class) using
`hp::VtablePatch`.  Four per-group trampolines call the right original
`doit_epilogue` then publish a seq-locked single-slot snapshot (pct/used/cap)
into a pre-allocated mailbox and signal a dedicated worker thread; **no Java
work happens on the VMThread** (AGENTS.md rule 8 — a listener that allocates
from inside `doit_epilogue` crashes the JVM outright, see CAUGHT_BUGS round 6).

The worker thread (attached at VMInit via `AttachCurrentThreadAsDaemon`)
drains the mailbox and runs the hook pipeline from a normal attached Java
thread, where allocation and nested GC scheduling are safe:

```
After every GC (worker thread, latest snapshot):
  1. Read heap used/capacity via CollectedHeap vtable (already snapshotted)
  2. Call HeapWatermark.checkWatermarks(pct) → int[] of triggered hook IDs
  3. For each hook ID:
       a. If fullGcFirst: call JVM_GC, re-check — skip if now below threshold
       b. Call HeapWatermark.fire(hookId, pct, usedBytes, capBytes)
```

JNI method IDs are resolved lazily on the first GC (Java is not yet up at
agent load time).  A `pthread_mutex` + `UNINIT/READY/FAILED` state machine
ensures init runs at most once and never retries after failure.

Whether the triggering GC was already a full collection is decided by the GC
operation's vptr (`VM_G1CollectFull`, `VM_GC_HeapInspection`), not by reading
`VM_GC_Operation::_full` — that field is not in `gHotSpotVMStructs`.

**fullGcFirst safety:** skipped when heap is ≥ 92 % full (a second GC at that
pressure is unlikely to reclaim enough and risks an OOM crash).  Also guarded
by a `compare_exchange` so only one thread drives the secondary GC at a time.

## Build

```sh
make all
```

Requires: Maven 3, JDK 25, Clang++ C++17, Apple Silicon macOS Sequoia.

## Test

```sh
make test                    # G1GC demo
pytest tests/agents/test_heap_watermark_hooks.py -v
```

The demo registers hooks at 40 %, 55 %, and 70 % (with `fullGcFirst`),
allocates until all three fire, then asserts:
- `HOOK-40-FIRED` — simple Runnable hook
- `HOOK-55-FIRED used=NMB cap=NMB pct=N.N%` — Listener with heap stats
- `HOOK-70-FIRED` — fullGcFirst hook
- `HOOK-DEREGISTER-OK` — a pre-cancelled hook never fired
- `DEMO-PASS`

The pytest suite also runs the demo under SerialGC and ParallelGC, and checks
threshold/cooldown semantics (a 100 % hook never fires, a 1 h cooldown fires
once), throwing and allocating listeners, revert-on-exit, and that a double
load is refused.

## Limitations

- Loading the agent twice (`-agentpath:` twice with the same library) fails VM
  startup deliberately: the second `Agent_OnLoad` cannot find its vtable slots
  (already patched by the first) and refuses with `no vtable patches succeeded`.
- Shutdown cost is bounded: during teardown the agent waits at most 3 s for
  its hook-dispatch worker; a worker wedged in user callback code is abandoned
  (it is a daemon and dies with the process) rather than hanging JVM shutdown.

## Verified on

SapMachine / OpenJDK 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)  
Vtable slots are discovered at load time (`hp::find_vtable_slot`); op classes
missing from a given JVM build (e.g. `VM_GC_Sync_Operation` on JDK 26) are
skipped with a log line.
