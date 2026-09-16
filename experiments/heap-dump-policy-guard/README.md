# heap-dump-policy-guard

JVMTI agent that silently refuses operator-triggered heap dumps
(`jcmd <pid> GC.heap_dump ...`) so no HPROF is written to disk.

## Technique

Patches `HeapDumpDCmd::execute(DCmdSource, JavaThread*)` (vtable slot 2) — the
diagnostic command behind `jcmd GC.heap_dump`. The replacement logs the attempt
(request source: AttachAPI / MBean / internal) and **drops** it, never
forwarding to the real `HeapDumper` path.

The blocked-request counter is exposed to the app via `registerNatives`.

## Demo

Self-invokes `jcmd GC.heap_dump /tmp/heap-dump-policy-guard.hprof` against its
own JVM and proves the guard makes it a silent no-op (output file absent,
blocked == 1).

## Building and testing

```sh
make -C experiments/heap-dump-policy-guard all
make -C experiments/heap-dump-policy-guard test    # DEMO-PASS on success
make -C experiments/heap-dump-policy-guard check   # PASS: heap-dump-policy-guard
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia

## Limitations

- Covers the `GC.heap_dump` dcmd path only.
- `HotSpotDiagnosticMXBean.dumpHeap()` may use a different direct JVM entry
  path and is not intercepted by this agent.