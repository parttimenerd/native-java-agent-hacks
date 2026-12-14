# tty-capture

Three JVMTI agents that capture what HotSpot prints through its internal
`tty` stream: `-XX:+PrintCompilation`, `-XX:+PrintInlining`, SIGQUIT thread
dumps, and anything else HotSpot sends to `tty->print(...)`. With the
`capture_ul` option they also capture `-Xlog` output written to stdout/stderr.

| Agent | Library | Output |
|---|---|---|
| **tty_compressor** | `build/libtty_compressor.{so,dylib}` | gzip file (`log_file_<date>_<time>_<pid>.gz`) |
| **tty_ws** | `build/libtty_ws.{so,dylib}` | live stream to a browser / WebSocket client, plus the same gzip file |
| **tty_jfr** | `build/libtty_jfr.{so,dylib}` | JFR events `me.bechberger.TtyLog` in your flight recording |

Libraries end in `.so` on Linux and `.dylib` on macOS; the examples below use
`.so`. Load the agent at JVM startup with `-agentpath:<absolute path>[=<options>]`.

> **Don't need an agent?** [`docs/alternatives.md`](docs/alternatives.md) —
> `-XX:+UnlockDiagnosticVMOptions -XX:+LogVMOutput -XX:LogFile=jit.log` may be enough.

## Build

```sh
make -C tty-capture        # all three agents + test programs, into tty-capture/build/
make -C tty-capture check  # end-to-end check of all three agents → "PASS: tty-capture"
```

Needs clang++ (C++20), a JDK 25+ (`JAVA_HOME` or `java` on `PATH`) and zlib
(`-lz`; on Debian/Ubuntu `apt install zlib1g-dev`). No other libraries: the
WebSocket handshake's SHA-1 is built in.

## tty_compressor — gzip file

```sh
java -agentpath:$PWD/tty-capture/build/libtty_compressor.so \
     -XX:+PrintCompilation -jar app.jar
# → ./log_file_20261214_152644_80060.gz   (in the JVM's working directory)

zcat log_file_*.gz | less     # macOS: gunzip -c log_file_*.gz | less
```

```
160    1       3       java.lang.Object::<init> (1 bytes)
160    2       3       java.lang.Byte::toUnsignedInt (6 bytes)
160    3       3       java.lang.String::hashCode (60 bytes)
```

The file is written at JVM exit (normal exit, `System.exit`, or SIGTERM/Ctrl-C;
not on SIGKILL or a crash). If nothing was printed through tty, **no file is
created**.

Every agent prints exactly one status line at startup and one at exit, so you
always learn where the output went (`quiet` turns both off):

```
tty-capture[compressor]: capturing tty → /srv/app/log_file_20261214_152644_80060.gz
...
tty-capture[compressor]: captured 1108 lines / 8177 bytes → /srv/app/log_file_20261214_152644_80060.gz
```

With `verbose` you additionally get the internals:

```
[tty-compressor] log file: /srv/app/log_file_20261214_152644_80060.gz
[tty-compressor] hooked defaultStream::write (vtable slot 1)
[tty-compressor] captured 1108 write(s), 8177 bytes raw
[tty-compressor] wrote /srv/app/log_file_20261214_152644_80060.gz
[tty-compressor] patch reverted and log closed
```

Capture GC logging as well, and keep the console quiet:

```sh
java -agentpath:$PWD/tty-capture/build/libtty_compressor.so=logdir=/var/log/jvm,capture_ul,skip_original_write \
     -XX:+PrintCompilation -Xlog:gc -jar app.jar
```

`-Xlog` lines are stored with their `[uptime][level][tags]` decorations, like
on the console: `[0.348s][info][gc] GC(0) Pause Full (System.gc()) 3M->1M(16M) 1.788ms`
(the console additionally pads the columns; decorations are fetched from
HotSpot's own `LogDecorations::decoration()`, and if that cannot be resolved
the lines are stored undecorated).

**Attach to a running JVM** (also supported, e.g. to start capturing a thread
dump). `jcmd` splits `key=value` arguments itself, so wrap the options in an
extra pair of quotes:

```sh
jcmd <pid> JVMTI.agent_load /abs/path/libtty_compressor.so '"logdir=/tmp,verbose"'
kill -3 <pid>      # the thread dump now goes into /tmp/log_file_*.gz as well
```

## tty_ws — live in the browser

```sh
java -agentpath:$PWD/tty-capture/build/libtty_ws.so=port=7655 \
     -XX:+PrintCompilation -jar app.jar
# stderr: tty-capture[ws]: streaming on http://127.0.0.1:7655 (backup → .../log_file_....gz)
# open http://127.0.0.1:7655    (dashboard: regex filter, auto-scroll, download)
```

- `GET /` serves the dashboard; `ws://<host>:<port>/ws` is the WebSocket
  stream (one text frame per line). Any WebSocket client works, e.g.
  `websocat ws://localhost:7655/ws`.
- Clients see lines written **after** they connect; the gzip backup
  (same name and rules as tty_compressor) has everything.
- **Security:** the server has no authentication or TLS, so it listens on
  **127.0.0.1 only** by default. `bind=<ipv4>` changes that (`bind=0.0.0.0`
  exposes everything the JVM prints — including thread dumps and class/method
  names — to the whole network). Do that only on trusted networks, or keep the
  default and use an SSH tunnel (`ssh -L 7655:127.0.0.1:7655 host`).
- Port already in use: the JVM keeps running, the agent prints
  `cannot listen on port 7655: Address already in use — live streaming
  disabled, gz backup still written`. Pick another `port=`.

Try it: `make -C tty-capture demo-ws` (runs until Ctrl-C).

## tty_jfr — JFR events

```sh
java -agentpath:$PWD/tty-capture/build/libtty_jfr.so \
     -XX:StartFlightRecording=filename=out.jfr \
     -XX:+PrintCompilation -jar app.jar

jfr print --events me.bechberger.TtyLog out.jfr        # or --json; or open in JMC
```

```
me.bechberger.TtyLog {
  startTime = 15:18:26.229 (2026-12-14)
  level = ""
  area = ""
  message = "319 1338  s    3       java.io.ByteArrayOutputStream::write (32 bytes)"
  eventThread = "tty-jfr-drain" (javaThreadId = 26)
}
```

- One event per line. tty lines have empty `level`/`area`; `-Xlog` lines
  (with `capture_ul`) carry their level and tag set, e.g.
  `level = "info"`, `area = "gc"`, `message = "GC(2) Pause Full (System.gc()) 6M->3M(32M) 5.667ms"`.
- Events are only recorded while a recording runs. Output printed before
  `-XX:StartFlightRecording` has started (the first few hundred ms) is not in
  the file; a recording started later with `jcmd <pid> JFR.start` sees output
  from then on.
- The event class is defined by the agent itself; nothing needs to be on the
  class path. In JMC: *Java Virtual Machine → Diagnostics → JVM TTY Write*.

## Options

Comma-separated after `=`: `-agentpath:/path/libtty_compressor.so=logdir=/tmp,verbose`.

| Option | Default | compressor | ws | jfr | Meaning |
|---|---|:-:|:-:|:-:|---|
| `logdir=<dir>` | `.` (JVM cwd) | ✓ | ✓ | | Directory for `log_file_<YYYYMMDD>_<HHMMSS>_<pid>.gz`; must exist |
| `path=<file.gz>` | — | ✓ | ✓ | | Exact output file (if it ends in `.gz`), otherwise same as `logdir=` |
| `file=<...>` | — | ✓ | ✓ | | Alias for `path=` |
| `port=<1-65535>` | `7655` | | ✓ | | HTTP/WebSocket port |
| `bind=<ipv4>` | `127.0.0.1` | | ✓ | | Listen address; `0.0.0.0` exposes the unauthenticated stream to the network |
| `capture_ul` | off | ✓ | ✓ | ✓ | Also capture `-Xlog` output that goes to stdout/stderr |
| `skip_original_write` | off | ✓ | ✓ | ✓ | Capture only; the console no longer shows the captured output |
| `verbose` | off | ✓ | ✓ | ✓ | Extra lifecycle messages and capture statistics on stderr |
| `quiet` | off | ✓ | ✓ | ✓ | Suppress the one startup and one exit status line (errors are still printed) |
| `soft_install` | off | ✓ | ✓ | ✓ | Don't report an error if the tty hook cannot be installed |

Unknown options, options the agent does not support (e.g. `port=` for
tty_compressor), empty values and invalid ports **stop the JVM at startup**
with a message naming the option and listing the valid ones:

```
[tty-compressor] ERROR: unknown option 'logdr=/tmp' (options: logdir=<dir>, path=<file.gz|dir>, ...)
Error occurred during initialization of VM
```

A log directory that does not exist also stops startup
(`could not open '/nope/log_file_....gz' for gzip output: No such file or directory`).

## What is captured

| Output | Captured? |
|---|---|
| `-XX:+PrintCompilation` | ✓ |
| `-XX:+UnlockDiagnosticVMOptions -XX:+PrintInlining` | ✓ |
| Thread dumps from SIGQUIT / `kill -3` (not `jcmd Thread.print`, which answers jcmd) | ✓ |
| Other `tty` output, e.g. `-XX:+PrintFlagsFinal`, `-XX:+PrintTieredEvents` | ✓ |
| `-Xlog:...` to stdout (default) or `:stderr` | with `capture_ul` |
| `-Xlog:...:file=<path>` | ✗ (already a file) |
| `System.out` / `System.err` | ✗ (Java streams, not tty) |

Unified Logging has no `tty` output: `-Xlog:gc::tty` is rejected by the JVM,
and `-Xlog:gc:tty` writes a *file* called `tty`. Use `capture_ul` instead.

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| No `log_file_*.gz` | Nothing went through tty (add e.g. `-XX:+PrintCompilation`), the JVM was killed with SIGKILL, or you are looking in the wrong directory — the startup status line (`tty-capture[...]: capturing tty → <path>`) shows the path. |
| `tty hook not installed: defaultStream::write is already redirected by another agent` | Two tty-capture variants (or another tty agent) in one JVM: only the first one hooks tty. `capture_ul` hooks of the others still work. |
| `already loaded in this JVM — ignoring the duplicate -agentpath` | The same library was given twice; the second one is ignored. |
| `missing '=<value>' ... wrap the options in an extra pair of quotes` | `jcmd JVMTI.agent_load` without the extra quotes, see above. |
| `-Xlog` lines missing | Add `capture_ul`; file outputs (`-Xlog:...:file=`) are never captured. |
| A few lines still on the console with `skip_original_write` | The hook is removed at JVM shutdown; compiler threads still printing then go to the console as usual. |
| No `TtyLog` events | No recording was running, or the output happened before it started. |
| `ws-lines-dropped=N` in the ws stats | The browser could not keep up (512-line queue); the gz backup is complete. |

## How it works

1. Resolve the private `tty` symbol in libjvm (Mach-O/ELF symbol scan) and the
   vtable slot of `defaultStream::write(const char*, size_t)` (by demangled
   name, no hard-coded slot).
2. Give that one `defaultStream` object a private copy of its vtable whose
   `write` slot points at the agent's hook (`hp::InstanceVtablePatch`); every
   other stream is untouched. The hook records the bytes and calls the
   original `write` (unless `skip_original_write`).
3. `capture_ul` patches `LogStdoutOutput::write` / `LogStderrOutput::write`
   (`hp::VtablePatch`). tty_jfr gets level and tags from
   `LogDecorations::decoration()` rather than from struct offsets.
4. Hooks only copy into fixed buffers (no allocation, no JNI — they can run
   with JVM locks held). tty_compressor/tty_ws flush a 64 KiB buffer with
   gzip level 9; tty_ws and tty_jfr reassemble writes into lines and hand them
   to a background thread (socket I/O / JNI `TtyLogEvent.emit`).
5. At `VMDeath` (and `Agent_OnUnload`) every patch is reverted and the output
   is flushed and closed.

Shared code lives in `agents/common/agent_common.h` (options, tty and UL
hooks, gzip buffer, line assembly); `agents/ws/ws_handshake.h` has the
self-contained SHA-1/base64 for the WebSocket handshake.

## Layout

```
tty-capture/
├── agents/common/agent_common.h      shared code (see above)
├── agents/compressor/tty_compressor.cpp
├── agents/ws/tty_ws.cpp, ws_handshake.h, ws_handshake_test.cpp
├── agents/jfr/tty_jfr.cpp, TtyLogEvent.java (embedded into the library)
├── test/      Test, GcLogTest, StressTtyTest, TtyDemo, OverheadBench (workloads)
├── bench/     measure_overhead.sh, run_renaissance.sh, test_matrix.sh
├── docs/      alternatives.md
└── samples/   tty_hijack_53348.log.gz (example capture)
```

## Tests

```sh
make -C tty-capture check       # compressor, ws (incl. handshake unit test), jfr
make -C tty-capture check-all   # + option errors, path=/logdir=, skip, capture_ul
python3 -m pytest tests/agents/test_tty_capture.py   # full behavioural suite
```

The pytest suite runs the workflows above end to end: capture equals console
output, gzip validity, every option, bad-option messages, SIGTERM flush,
`jcmd` attach, a real WebSocket client receiving a thread dump, `jfr print`
of line-shaped events with UL level/tags, and several variants in one JVM.
Checks run in scratch directories under `/tmp`, never in the source tree.

## Benchmarks

`make bench-overhead` (per-write hook cost), `make bench-renaissance`
(Renaissance suite, downloads the JAR), `make bench-matrix` (several JDKs ×
flag combinations). Measured on SapMachine 25, Apple M3 Pro: about 500 ns per
captured write, < 0.2% wall-clock overhead on Renaissance, ~4× gzip ratio on
PrintCompilation output.

## Limitations

- Captures only what HotSpot writes through its `tty` stream (and, with
  `capture_ul`, Unified Logging stdout/stderr outputs). `System.out` /
  `System.err` and `-Xlog:...:file=` outputs are not captured.
- `tty_ws` has no authentication or TLS. It binds 127.0.0.1 by default;
  `bind=0.0.0.0` exposes the stream to anyone who can reach the port.
- Captured `-Xlog` lines carry `[uptime][level][tags]` decorations but not
  the console's column padding.
- On a real unload (`Agent_OnUnload` without JVM exit) `tty_ws` server and
  client threads may still be running when the library is unmapped; normal
  JVM exit is fine.
- Load at startup (`-agentpath`); `jcmd JVMTI.agent_load` works but needs the
  extra quoting described under Troubleshooting.

## Verified on

- SapMachine / OpenJDK 25 · aarch64 · macOS Sequoia (also SapMachine 26)
- SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)

`HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long)` assumes
LP64 (`size_t` == `unsigned long`); Windows is not supported.
