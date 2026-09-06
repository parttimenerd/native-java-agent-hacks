# heap-watermark-hooks

A JVMTI agent that lets Java applications register callbacks that fire when
heap usage crosses a configurable watermark after a GC.

## What it does

After every GC the agent reads the heap's `used()` and `capacity()` and calls
back into Java for any registered hook whose threshold has been crossed and
whose cooldown has elapsed.  Each hook independently controls:

- **threshold** — fraction of max heap (e.g. `0.80` = 80 %)
- **fullGcFirst** — optionally trigger a full GC and re-check before firing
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
`HeapWatermark` is accessible regardless of the application classloader.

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
`doit_epilogue` then run shared hook-dispatch logic:

```
After every GC:
  1. Call original doit_epilogue (releases Heap_lock)
  2. Read heap used/capacity via CollectedHeap vtable
  3. Call HeapWatermark.checkWatermarks(pct) → int[] of triggered hook IDs
  4. For each hook ID:
       a. If fullGcFirst: call JVM_GC, re-check — skip if now below threshold
       b. Call HeapWatermark.fire(hookId, pct, usedBytes, capBytes)
```

JNI method IDs are resolved lazily on the first GC (Java is not yet up at
agent load time).  A `pthread_mutex` + `UNINIT/READY/FAILED` state machine
ensures init runs at most once and never retries after failure.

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
pytest tests/test_agents.py -k heap_watermark_hooks -v   # 8 pytest cases
```

The demo registers hooks at 40 %, 55 %, and 70 % (with `fullGcFirst`),
allocates until all three fire, then asserts:
- `HOOK-40-FIRED` — simple Runnable hook
- `HOOK-55-FIRED used=NMB cap=NMB pct=N.N%` — Listener with heap stats
- `HOOK-70-FIRED` — fullGcFirst hook
- `HOOK-DEREGISTER-OK` — a pre-cancelled hook never fired
- `DEMO-PASS`

The pytest suite also runs the demo under SerialGC and ParallelGC.

## Platform

SapMachine / OpenJDK 25 aarch64 macOS Sequoia.
Vtable slot numbers confirmed for this build; verify with `nm`/`lldb` on
other JVM versions before use.
