# system-gc-guard

JVMTI agent that silently refuses operator-triggered explicit GC
(`jcmd <pid> GC.run`) — jcmd reports "Command executed successfully" while
zero collections actually run.

## Technique

Patches `SystemGCDCmd::execute(DCmdSource, JavaThread*)` (vtable slot 2) —
the diagnostic command behind `jcmd GC.run`. The replacement logs the attempt
(request source: AttachAPI / MBean / internal) and **drops** it, never
forwarding to `Universe::heap()->collect()`. The jcmd reply is empty either
way, so the operator sees success.

**Why this slot:** `System.gc()` from Java code goes through
`java_lang_System` → `Runtime.gc` native → `Universe::heap()->collect`
directly and never touches the dcmd. This is specifically a perimeter guard
against *operator*-triggered explicit GCs via the attach/mbean surface — the
classic "someone ran `jcmd GC.run` to 'fix' memory pressure and froze the
app" incident. Unlike `-XX:+DisableExplicitGC`, it requires no JVM flag and
can target only the attach path.

The blocked-request counter is exposed to the app via `registerNatives` —
the same bridge a real deployment would wire to metrics.

## Demo

Self-invokes `jcmd GC.run` against its own JVM and proves the guard makes it
a silent no-op (GC collection counters unchanged, blocked == 1). A negative
control on a stock JVM shows the same `jcmd GC.run` increments the count.

## Building and testing

```sh
make -C experiments/system-gc-guard all
make -C experiments/system-gc-guard test    # DEMO-PASS on success
make -C experiments/system-gc-guard check   # PASS: system-gc-guard
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia
- 🍎 SapMachine 24, aarch64 macOS Sequoia
- 🍎 SapMachine 21, aarch64 macOS Sequoia
- Source-verified against jdk-28+13: `SystemGCDCmd::execute` is still the
  one-liner `Universe::heap()->collect(GCCause::_dcmd_gc_run)`, and
  `System.gc()` still bypasses the dcmd (`JVM_GC` → `collect(_java_lang_system_gc)`).

## Limitations

- `System.gc()` application calls are **not** intercepted by design (they
  bypass the dcmd entirely).
- Heap-triggered GCs (allocation failure, metadata threshold) are untouched —
  the JVM can still collect whenever it needs to.
