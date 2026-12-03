# tty-capture

Three JVMTI agents that intercept every string the JVM writes through its
internal `tty` stream (`defaultStream`) — the same stream used by
`-XX:+PrintCompilation`, deoptimisation notices, SIGQUIT thread dumps, and any
`tty->print_cr(...)` call in HotSpot source.

| Agent | Binary | What it does |
|---|---|---|
| **tty_compressor** | `libtty_compressor` | Writes a gzip-compressed log file on VM exit |
| **tty_ws** | `libtty_ws` | Streams each line live to a browser over WebSocket; also writes a gz backup |
| **tty_jfr** | `libtty_jfr` | Emits each write as a custom JFR event (`me.bechberger.TtyLog`); add `capture_ul` to also hook UL stdout/stderr outputs |

> **Don't need an agent?** Read [`docs/alternatives.md`](docs/alternatives.md) —
> `-XX:+UnlockDiagnosticVMOptions -XX:+LogVMOutput -XX:LogFile=jit.log` may be enough.

## Quick start

```sh
# Build all three agents
make -C tty-capture all

# Capture JIT compilation log to a gz file (tty_compressor)
java -agentpath:/path/to/libtty_compressor.dylib=verbose \
     -XX:+PrintCompilation -cp . MyApp
# → writes log_file_YYYYMMDD_HHMMSS_<pid>.gz

# Stream live to browser on :7655 (tty_ws)
java -agentpath:/path/to/libtty_ws.dylib=port=7655 \
     -XX:+PrintCompilation -cp . MyApp
# → open http://localhost:7655

# Emit as JFR events (tty_jfr)
java -agentpath:/path/to/libtty_jfr.dylib \
     -XX:StartFlightRecording=filename=out.jfr,dumponexit=true \
     -XX:+PrintCompilation -cp . MyApp
jfr print --events me.bechberger.TtyLog out.jfr

# Also capture -Xlog:gc (UL output) with any agent:
java -agentpath:/path/to/libtty_jfr.dylib=capture_ul \
     -Xlog:gc -XX:StartFlightRecording=filename=out.jfr,dumponexit=true \
     -cp . MyApp
```

---

## Layout

```
tty-capture/
├── agents/
│   ├── common/agent_common.h       shared: LogBuffer, Stats, path helpers, diagnostics
│   ├── compressor/tty_compressor.cpp
│   ├── ws/tty_ws.cpp
│   └── jfr/tty_jfr.cpp + TtyLogEvent.java
├── test/          Test.java  StressTtyTest.java  GcLogTest.java
│                  OverheadBench.java  TtyDemo.java
├── bench/         run_renaissance.sh  measure_overhead.sh  test_matrix.sh
├── docs/          alternatives.md
├── samples/       tty_53348.log.gz  (example capture)
└── Makefile
```

---

## Build

```sh
make                          # all three agents + test/Test.class
make libtty_compressor.dylib  # gz agent only
make libtty_ws.dylib          # WebSocket agent only
make libtty_jfr.dylib         # JFR agent only
```

**Requires:** clang++ with C++20, zlib (`-lz`), JVMTI headers, macOS CommonCrypto (WS only).

---

## What is captured

Anything written through HotSpot's global `tty` (`defaultStream`):

| Flag / event | Captured? |
|---|---|
| `-XX:+PrintCompilation` | ✓ |
| `-XX:+PrintDeoptimizationDetails` | ✓ |
| `-XX:+PrintInlining`, `-XX:+PrintNMethods` | ✓ |
| `-XX:+PrintTieredEvents` | ✓ |
| SIGQUIT / `kill -3` thread dumps | ✓ |
| `-Xlog:*::tty` (any UL tag routed to tty) | ✓ |
| `-Xlog:gc` (UL to stdout, not tty) | ✗ by default · ✓ with `capture_ul` (compressor/ws/jfr) |
| `-Xlog:gc::stderr` (UL to stderr) | ✗ by default · ✓ with `capture_ul` (compressor/ws/jfr) |
| `System.out` / `System.err` | ✗ |

Route Unified Logging through `tty` with the third `-Xlog` field for selective capture:

```sh
# GC + safepoints into the gz (only these tags captured):
java -agentpath:libtty_compressor.dylib \
     -XX:+PrintCompilation \
     -Xlog:gc*,safepoint::tty \
     -cp . MyApp
```

Or use `capture_ul` to capture **all** UL stdout/stderr output automatically:

```sh
# Capture everything including -Xlog:gc (stdout) and -Xlog:gc::stderr:
java -agentpath:libtty_compressor.dylib=capture_ul \
     -XX:+PrintCompilation \
     -Xlog:gc \
     -cp . MyApp
```

---

## tty_compressor

```sh
java -agentpath:/path/to/libtty_compressor.dylib=logdir=/var/log/jvm,verbose \
     -XX:+PrintCompilation -Xlog:gc*::tty \
     -cp . MyApp
```

Output: `log_file_20260930_121530_12345.gz` — gzip level 9, ~3.9× compression.

**Options:**

| Option | Default | Description |
|---|---|---|
| `logdir=<path>` | `.` | Directory for the timestamped `.gz` file |
| `path=<path>` | — | Exact `.gz` file path, or directory if no `.gz` suffix |
| `file=<path>` | — | Alias for `path=` |
| `verbose` | off | Print lifecycle messages and capture stats to stderr |
| `skip_original_write` | off | Capture without forwarding (silences JVM tty output) |
| `soft_install` | off | Load even if the vtable hook fails |
| `capture_ul` | off | Also capture UL output routed to stdout/stderr (e.g. `-Xlog:gc`) |

Unknown or empty-value options fail startup (`JNI_ERR`).

**Dynamic attach** (agent not loaded at startup):

```sh
jcmd <pid> JVMTI.agent_load /abs/path/libtty_compressor.dylib logdir=/tmp
```

---

## tty_ws

```sh
java -agentpath:/path/to/libtty_ws.dylib=port=7655,verbose \
     -XX:+PrintCompilation -Xlog:gc*::tty \
     -cp . MyApp
# then open http://localhost:7655
```

Streams each tty line live to any number of browser tabs. Also writes a gz
backup on VM exit (same naming convention as tty_compressor).

**Options:**

| Option | Default | Description |
|---|---|---|
| `port=<n>` | `7655` | HTTP/WebSocket listen port (1–65535) |
| `logdir=<path>` | `.` | Directory for the gz backup |
| `path=<path>` / `file=<path>` | — | Exact gz file path or directory |
| `verbose` | off | Lifecycle messages to stderr |
| `skip_original_write` | off | Capture without forwarding |
| `soft_install` | off | Load even if the hook fails |
| `capture_ul` | off | Also capture UL output routed to stdout/stderr |

---

## tty_jfr

```sh
java -agentpath:/path/to/libtty_jfr.dylib \
     -XX:StartFlightRecording=filename=out.jfr,dumponexit=true \
     -XX:+PrintCompilation \
     -cp . MyApp
jfr print --events me.bechberger.TtyLog out.jfr
```

Hooks `_tty` (for `PrintCompilation` etc.) by default. Add `capture_ul` to also
capture `-Xlog:...:stdout` / `:stderr` output via `LogStdoutOutput` /
`LogStderrOutput`, without needing `::tty` routing.

**Options:**

| Option | Default | Description |
|---|---|---|
| `verbose` | off | Lifecycle messages to stderr |
| `capture_ul` | off | Also capture UL output routed to stdout/stderr (e.g. `-Xlog:gc`) |
| `skip_original_write` | off | Capture without forwarding (silences JVM tty output) |
| `soft_install` | off | Load even if a vtable hook fails |

---

## Test suite

```sh
make check-all          # 27 checks across all three agents
make check              # compressor basics
make check-ws           # WS agent basics
make check-jfr          # JFR events present in recording
make bench-overhead     # per-write hook cost (4-configuration micro-benchmark)
make bench-renaissance  # Renaissance suite overhead (downloads JAR on first run)
```

**Check coverage:**

| Area | Checks |
|---|---|
| compressor: gz written, bytes, compile lines | `check` |
| compressor: verbose, stats, logdir, path-gz, file-alias | `check-verbose` `check-stats` `check-logdir` `check-path-gz` `check-file-alias` |
| compressor: skip, unknown-opt, empty values, PID in name | `check-skip` `check-unknown-opt` `check-empty-path` `check-empty-logdir` `check-pid` |
| compressor: no-tty → no gz, soft_install, stress, gz integrity | `check-no-flags-empty` `check-soft-install` `check-stress` `check-gz-content` |
| GC routing: `::tty` captured, `::stdout` not captured | `check-gc-tty` `check-gc-ul-not-captured` |
| WS: gz backup, verbose, skip, unknown-opt, gz valid | `check-ws` `check-ws-verbose` `check-ws-skip` `check-ws-unknown-opt` `check-ws-gz` |
| JFR: events present, verbose, unknown-opt, skip, soft_install, capture_ul | `check-jfr` `check-jfr-verbose` `check-jfr-unknown-opt` `check-jfr-skip` `check-jfr-soft-install` `check-jfr-ul` |

---

## Overhead (tty_compressor)

Measured on SapMachine 25, aarch64, Apple M3 Pro.

| Run | Mean inner-loop time | Notes |
|---|---|---|
| No agent, no PrintCompilation | ~240 ms | baseline |
| + `-XX:+PrintCompilation` | ~242 ms | JIT logging cost |
| + agent, no PrintCompilation | ~241 ms | hook inactive |
| + agent + PrintCompilation | ~243 ms | hook active |
| **Net hook overhead** | **~1 ms / ~2000 writes** | **≈ 500 ns/write** |

Renaissance suite (4 workloads, 3 reps each): **< 0.20% wall-clock overhead**.

Compression: 2 593 B raw → 667 B gzip = **3.9× ratio, 74% smaller**.

Run `make bench-overhead` and `make bench-renaissance` to reproduce on your machine.

---

## Compatibility

Verified on **SapMachine / OpenJDK 11, 17, 21, 25** — aarch64 macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
`defaultStream` vtable slot 1 = `write(const char*, size_t)` across all versions.

Run `make bench-matrix` (or `bash bench/test_matrix.sh`) to validate against
multiple Java installations.

**Windows:** `HP_SLOT_ARGS` uses `unsigned long` for mangling; on LLP64 Windows
this diverges from `size_t`. Verify the mangled symbol before claiming Windows
support. See the note in `agents/compressor/tty_compressor.cpp`.

---

## Technique

Per-instance vtable swap on the heap-allocated `defaultStream` object:

1. Resolve `_tty` in `libjvm` via Mach-O `LC_SYMTAB` scanning.
2. `malloc` a private copy of the vtable, patch slot 1 (`write`), swap the vptr atomically.
3. `hooked_write` buffers writes into a fixed `LogBuffer`; calls through to the original.
4. On `VMDeath`, flush + gzip (level 9) + close.

No `vm_protect`, no safepoint, no JVMTI instrumentation APIs. Reverting swaps the vptr back.
Details: [`hotpatch/README.md`](../hotpatch/README.md).
