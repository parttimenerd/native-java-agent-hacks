# Alternatives to tty-compressor

tty-compressor works by patching the `defaultStream` vtable at runtime to
intercept every write to the JVM's internal `tty` stream.  This is powerful,
but it is also the most complex approach.  Before reaching for the agent,
consider the standard JVM options described here.

---

## What "tty output" actually means

Inside HotSpot, `tty` is a pointer to the `defaultStream` singleton — an
`outputStream` subclass that writes to `stderr` by default.  The following
flags all write through `tty`:

| Flag | What it emits |
|------|--------------|
| `-XX:+PrintCompilation` | One line per compiled method (tier, size, name) |
| `-XX:+PrintDeoptimizationDetails` | Deoptimisation events with reason codes |
| `-XX:+PrintInlining` | Inlining decisions inside compiled methods |
| `-XX:+PrintNMethods` | Compiled-method summaries |
| `-XX:+PrintTieredEvents` | Tiered-compilation state transitions |
| `kill -QUIT <pid>` / Ctrl+\\ | Full thread dump |

The Unified Logging framework (`-Xlog:*`) uses a **separate** output path and
does **not** go through `tty` by default — see the routing note below.

---

## Option 1 — `-XX:+LogVMOutput -XX:LogFile=<path>` (closest built-in equivalent)

```bash
java \
  -XX:+UnlockDiagnosticVMOptions \
  -XX:+LogVMOutput \
  -XX:LogFile=/tmp/jvm.log \
  -XX:-DisplayVMOutput \
  -XX:+PrintCompilation \
  -Xlog:disable \
  -jar app.jar
```

`-XX:+LogVMOutput` tees every `tty` write into the file named by
`-XX:LogFile`.  `-XX:-DisplayVMOutput` suppresses the duplicate copy on
`stderr` (flag availability varies by JVM vendor — omit if not recognised).

**Comparison with tty-compressor**

| Property | `-XX:+LogVMOutput` | tty-compressor |
|---|---|---|
| Captures tty output | ✓ | ✓ |
| Requires agent loading | No | Yes (`-agentpath`) |
| Requires diagnostic unlock | Yes (`-XX:+UnlockDiagnosticVMOptions`) | No |
| Output format | Plain text | gzip level 9 |
| Compression | None | ~4× |
| Suppress stderr duplicate | `-XX:-DisplayVMOutput` (vendor-specific) | `skip_original_write` option |
| Dynamic attach (running JVM) | No | Yes (`jcmd JVMTI.agent_load`) |
| Captures `-Xlog:*::tty` | Yes | Yes |
| Available since | JDK 6 | Any version with matching vtable |

> **Bottom line**: if you only need a plain-text file of `tty` output and
> can tolerate the diagnostic flag unlock, `-XX:+LogVMOutput` is the simplest
> choice.  Use tty-compressor when you need compression, dynamic attach, or
> cannot use diagnostic flags in production.

---

## Option 2 — `-XX:+LogCompilation -XX:LogFile=<path>` (XML, richer data)

```bash
java \
  -XX:+UnlockDiagnosticVMOptions \
  -XX:+LogCompilation \
  -XX:LogFile=/tmp/hotspot.log \
  -jar app.jar
```

Writes a detailed **XML** compilation log to the specified file.  The format
includes every compilation task, inlining tree, and phase timing — far more
detail than `-XX:+PrintCompilation`.  Use [JITWatch](https://github.com/AdoptOpenJDK/jitwatch)
to visualise it.

**Caveats**

- Files are large: 50–500 MB for a 60-second run of a real workload.
- Requires `-XX:+UnlockDiagnosticVMOptions`.
- The XML is structured but verbose — not suitable for streaming analysis.

---

## Option 3 — JFR `jdk.Compilation` event

```bash
java \
  -XX:StartFlightRecording=filename=out.jfr,settings=profile \
  -jar app.jar

jfr print --events jdk.Compilation out.jfr
```

Java Flight Recorder records compilation events as structured binary data.
The `jdk.Compilation` event includes method name, compilation level, and
duration.  It does **not** include free-form diagnostic text (deopt reasons,
inlining decisions, etc.).

The JFR variant of this project (`libtty_hijack_jfr`) bridges both worlds:
it captures the raw `tty` text **and** emits each write as a custom JFR event
(`me.bechberger.TtyLog`), so you can correlate JIT compilation events with
GC events and application traces in a single `.jfr` file.

**Comparison with tty-compressor**

| Property | JFR native | tty-compressor (JFR variant) |
|---|---|---|
| Compilation events | `jdk.Compilation` (structured) | `me.bechberger.TtyLog` (raw text) |
| GC / other events | All JFR events | All JFR events |
| Free-form tty text | No | Yes |
| Overhead | Very low | Low |
| Tooling | JDK Mission Control, `jfr print` | JDK Mission Control, `jfr print` |

---

## Option 4 — Shell redirect + gzip

```bash
# Capture tty (stderr) to a gzip file, suppress stdout clutter.
java -XX:+PrintCompilation -Xlog:disable -jar app.jar \
  2>&1 1>/dev/null | gzip -9 > /tmp/jit.log.gz
```

The simplest possible approach.  Works without any agent or diagnostic flags.

**Caveats**

- Mixes all `stderr` output (application + JVM) — no clean separation.
- Pipe buffering can delay delivery and lose the tail of the log on SIGKILL.
- `gzip` compression happens in a separate process; on a loaded host this
  can add latency to the JVM's `tty` writes if the pipe buffer fills.
- Cannot be attached to a running JVM.

---

## Option 5 — Per-method filter (low-noise option)

```bash
java \
  -XX:CompileCommand="option,com/example/HotClass::hotMethod,PrintCompilation" \
  -jar app.jar
```

Available since JDK 17 (JDK-8255746).  Enables `PrintCompilation` output
for a single method, avoiding the global noise of `-XX:+PrintCompilation`.
Useful during development when you know exactly which method you care about.

---

## Routing Unified Logging output through tty

`-Xlog` destinations include `stdout`, `stderr`, and `file=<path>` — but also
**`tty`**, which routes the UL output through the `defaultStream` and is
therefore captured by tty-compressor:

```bash
# GC logs → tty → captured by agent
java -agentpath:.../libtty_compressor.dylib \
     -XX:+PrintCompilation \
     "-Xlog:gc*::tty" \
     -jar app.jar
```

```bash
# GC logs → stdout → NOT captured by agent
java -agentpath:.../libtty_compressor.dylib \
     -XX:+PrintCompilation \
     "-Xlog:gc::stdout" \
     -jar app.jar
```

This makes tty-compressor a general capture mechanism for any JVM diagnostic
output, not just `-XX:+PrintCompilation`.

---

## Decision tree

```
Need compression?
├── Yes → tty-compressor (logdir= or path=)
└── No
    ├── Need dynamic attach to running JVM?
    │   └── Yes → tty-compressor (jcmd JVMTI.agent_load)
    └── No
        ├── Can unlock diagnostic flags in production?
        │   ├── Yes → -XX:+LogVMOutput -XX:LogFile=<path>
        │   └── No → shell redirect:  java ... 2>jit.log
        └── Want structured events (JMC/JFR toolchain)?
            └── Yes → -XX:StartFlightRecording  (+ tty_hijack_jfr for full text)
```

---

## Summary table

| Approach | tty captured | GC (UL) captured | Compressed | Agent | Diag flags |
|---|:---:|:---:|:---:|:---:|:---:|
| **tty-compressor** (this project) | ✓ | via `::tty` | gzip | yes | no |
| `-XX:+LogVMOutput -XX:LogFile` | ✓ | via `::tty` | no | no | yes |
| `-XX:+LogCompilation -XX:LogFile` | partial (XML) | no | no | no | yes |
| JFR `jdk.Compilation` | no (structured only) | all JFR | binary | no | no |
| Shell `2>&1 \| gzip` | ✓ | via stderr | gzip | no | no |
| Per-method `CompileCommand` | one method | no | no | no | no |
