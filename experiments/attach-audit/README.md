# attach-audit

JVMTI agent that audits selected operator-facing attach / `jcmd` diagnostic
commands — who asked, when, and which command ran — without altering command
behavior or output.

## Technique

Uses sanctioned shared-vtable hooks on selected `DCmd::execute` entry points and
always forwards to the original implementation. The current MVP patches:

- `SystemGCDCmd::execute` → `GC.run`
- `HeapDumpDCmd::execute` → `GC.heap_dump`
- `ThreadDumpDCmd::execute` → `Thread.print`
- `ThreadDumpToFileDCmd::execute` → `Thread.dump_to_file`
- `JfrStartFlightRecordingDCmd` / `JfrConfigureFlightRecorderDCmd` /
  `JfrDumpFlightRecordingDCmd` / `JfrStopFlightRecordingDCmd` execute slots

For each request the agent logs a BEFORE/AFTER audit line to stderr and updates
per-command + per-source counters exposed back to Java via `RegisterNatives`.

## Demo

The demo self-invokes:

- `jcmd <pid> Thread.print`
- `jcmd <pid> JFR.start ...`
- `jcmd <pid> JFR.stop ...`

and proves the commands still work while the audit summary reports all three as
AttachAPI requests. On this JVM build, `JFR.start` also triggers internal
follow-on `Thread.print` activity, which the audit captures honestly.

## Build / run

```sh
make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/experiments/attach-audit clean all check
```

## Verified on

- SapMachine 25, aarch64 macOS Sequoia

## Limitations

- This is an intentionally scoped audit surface, not a universal attach tracer
- It focuses on operator-facing DCmds rather than lower-level attach socket I/O
- Command arguments are not yet decoded from the private parser structures