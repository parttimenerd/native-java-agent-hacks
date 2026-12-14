# structured-jvm-log-bridge

Observation-only JVMTI agent that hooks `defaultStream::write` on the JVM's
global `tty` stream, parses simple `-Xlog` decorations when present, and
bridges structured records to Java through a native callback.

## Technique

- Resolve the live `_tty` singleton with `hp::find_symbol`
- Use `hp::InstanceVtablePatch` to patch the `defaultStream::write(const char*,
  size_t)` slot of that one object (slot resolved at load time via
  `hp::find_vtable_slot`; other `defaultStream` instances are untouched)
- In the hot-path hook, copy the write into a bounded C++ ring buffer and then
  forward to the original `defaultStream::write`
- A dedicated daemon thread attaches to the JVM and drains buffered records into
  `Demo.recordLog(level, area, message)`

This stays within repo constraints:

- no bytecode rewriting
- no debugger APIs
- no hard-coded defaultStream slot literals
- patch reverted on `VMDeath` and agent unload/removal

## Demo

The demo enables `-Xlog:gc=info:stderr` plus `-XX:+PrintCompilation`, triggers a
few JVM tty writes, then asserts that:

- records were seen and emitted back into Java
- writes were successfully bridged back into Java with non-zero emitted count
- parsing into `level`/`area` and GC-specific text is opportunistic on the
  `_tty` path and may remain sparse on this JVM build
- no records were dropped in the bounded buffer during the demo

The pytest suite additionally checks that the JVM's own tty output (e.g.
`-XX:+PrintCompilation` lines) still reaches stdout unchanged, that an
application without a `Demo` class runs normally, and that a foreign `Demo`
class without the natives is tolerated.

## Options

`quiet` | `verbose` (log level only).

## Building and testing

```sh
make -C experiments/structured-jvm-log-bridge all
make -C experiments/structured-jvm-log-bridge test
make -C experiments/structured-jvm-log-bridge check
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia
- 🐧 SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)

## Limitations

- This experiment hooks only the `_tty` `defaultStream` path.
- Structured parsing is intentionally minimal and only understands simple
  `[time][level][tags] message` `-Xlog` formatting when those decorations reach
  the `_tty` path; many writes still arrive as unstructured text.
- The Java bridge is demo-oriented; production-style consumers would likely use
  a dedicated Java helper class rather than `Demo.recordLog`.