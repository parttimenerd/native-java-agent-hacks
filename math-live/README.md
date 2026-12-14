# math-live

Interactive `Math.*` patcher with a live browser UI. A JLine REPL lets you call
`Math.min`, `Math.max`, `Math.abs`, `Math.floor`, and `Math.random()`. A JVMTI
agent intercepts those calls using `Method*` surgery (not the JVMTI debugger
API), and a browser page at `http://localhost:7654` shows the current patch
state in real time.

## Demo

```
$ make run
REPL prompt: math> min(3, 7)
3
math> min(3, 7)   ← (after setting min → Always 0 in browser)
0
math> min(3, 7)   ← (after setting min → Swap with max)
7
math> random()    ← (after enabling random override = 0.42)
0.42
```

Open `http://localhost:7654` while the REPL is running.

## Architecture

```
Browser ──HTTP──▶ agent HTTP server (C++, 127.0.0.1:7654)
                        │ POST /control: switch mode = atomic pointer store
                        ▼
                  Method::_i2i_entry / _from_interpreted_entry  (Metaspace)
                        │
REPL (MathCalc.java) ── Math.min/max/abs/floor/random ──▶ machine-code stub
```

| File | Role |
|---|---|
| `src/main/java/MathCalc.java` | JLine 3 REPL calling the real `java.lang.Math` |
| `agent/math_live_agent.cpp` | JVMTI lifecycle, `Method*` surgery, `/control` + `/status` |
| `agent/aarch64_stubs.cpp` | Generates the replacement method bodies (aarch64 machine code) |
| `agent/x86_64_stubs.cpp` | Same stubs for Linux x86_64 (the agent `Makefile` picks one by `uname -m`) |
| `agent/http_server.cpp` | Minimal loopback HTTP server (bounded, timeouts) |
| `agent/ui_html.h` | Embedded Alpine.js + D3 dashboard served at `/` |
| `check_headless.py` | Self-contained `make check` driver (no browser) |

## Technique: `Method*` surgery

**The core trick:** overwrite `Method::_from_interpreted_entry` and
`Method::_i2i_entry` in HotSpot Metaspace so the interpreter jumps to a
hand-written stub (aarch64 or x86_64) in an executable `mmap` page (`MAP_JIT` on macOS) instead of the real
method body.

```
Metaspace:
  Method* for Math.min
    _from_interpreted_entry ──→ stub for the current mode
    _i2i_entry              ──→ stub for the current mode

Stub page (one per method):
  0x000 normal:   count call; ldr w0,[x20]; ldr w1,[x20,#8]; cmp; csel  → min/max
  0x080 zero:     count call; mov x0,#0
  0x100 swapped:  count call; same as normal with the condition reversed
                  (every stub ends with: mov sp,x19; ret)
  0x200 literal pool: &counter, &override flag, &override value, original entry
```

`Math.random`'s single stub checks the override flag: if set it returns the
override value, otherwise it tail-jumps into the *original* interpreter entry,
so the honest mode really is random.

Field offsets (`_from_interpreted_entry` at `+0x…`) are read at load time from
`gHotSpotVMStructs` — HotSpot's own introspection table, used by
async-profiler and `jhsdb`. No hard-coded offsets.

`Method*` resolution: `jmethodID` → `Method*` via the private libjvm function
`Method::checked_resolve_jmethod_id(_jmethodID*)`, located by demangled name
with `hp::find_fn_by_demangled` (symbol-table walk, like `dlsym` but for
private symbols).

### Why not vtable patching?

`Math.min`, `Math.max`, etc. are **static Java methods**. Static methods have
no C++ virtual dispatch — there is no vtable slot to patch. `Method*` surgery
on `_from_interpreted_entry` is the right lever.

### Interpreter-only limitation

The JIT compiler resolves call targets at compile time and emits a direct call
instruction (or inlines the method body entirely). Once a call site is JIT
compiled, the `_from_interpreted_entry` pointer is never consulted again.

**Effect:**
1. First ~10,000 invocations → interpreted → stub fires.
2. After JIT compilation → stub bypassed.
3. Use `make run-xint` to force interpreter-only mode (10–50× slower but patches
   are universally effective).

JDK code calls `Math.min`/`max`/`abs` too, so a "lying" mode can break JDK
internals (string concatenation, JLine's terminal layout, ...) — that is the
point of the demo, not a bug. The headless check uses `Math.random` for this
reason.

### aarch64 stub ABI

| Register | Role |
|---|---|
| `x20` | Java expression stack (last-pushed arg at `[x20]`, previous at `[x20+8]`) |
| `x19` | Sender SP (moved back into `sp` before `ret`) |
| `x12` | `Method*` (left untouched for the random tail-jump) |
| `x9`, `x10` | Scratch (counter update, literal loads) |
| `lr` | Return address |
| `w0` | Integer return value |
| `d0` | Double return value |

### x86_64 stub ABI

At an interpreted method entry the caller's `invokestatic` has pushed the return
address, so the stack looks like `[rsp]` = return address, `[rsp+8]` = last
argument, `[rsp+16]` = previous int argument (a `double` argument sits at
`[rsp+8]`).

| Register | Role |
|---|---|
| `rsp` | `[rsp]` return address; Java arguments start at `[rsp+8]` |
| `r13` | Sender SP (`rsp+8`); a plain `ret` leaves `rsp == r13`, like the interpreter's `remove_activation` |
| `rbx` | `Method*` (left untouched for the random tail-jump) |
| `r10`, `r11` | Scratch (counter `LOCK INC`, immediates, `cmov` operand) |
| `eax` | Integer return value |
| `xmm0` | Double return value |

The caller's return entry rebuilds its own expression-stack pointer from the
frame's `last_sp` slot and pushes `eax`/`xmm0` per the callee's result type, so
the stub does not pop arguments. Mode "normal" for `Math.random` tail-jumps to the
saved original `_i2i_entry` with `rsp`/`rbx`/`r13` untouched. Absolute addresses
are embedded as 64-bit immediates (no literal pool). Like on aarch64, the stubs
only intercept interpreted call sites; no intrinsic needs to be disabled
(`min`/`max`/`abs(int)`/`floor`/`random` have no template-interpreter intrinsic
entry), but `-Xint` (`make run-xint`) is required for universal coverage.

### Math.random() attack surface

`Math.random()` specifically has more attack vectors than the other methods:

| Technique | Coverage |
|---|---|
| `_from_interpreted_entry` swap (this agent) | Interpreted only |
| `_code` swap (nmethod pointer) | Non-inlined compiled call sites |
| `_constMethod` swap (trick JIT profiling) | Survives recompile (blocked by intrinsification) |
| Seed `AtomicLong` field write | All tiers, undetectable at Java level |
| Static field swap (`RandomNumberGeneratorHolder.randomNumberGenerator`) | All tiers |

This agent implements the first variant. The others are documented in
`hotpatch/README.md`.

## Build

```sh
cd math-live
make        # builds the jar + agent/build/libmath_live.{dylib,so}
```

**Requirements:** Maven 3.x · JDK 25 · Clang++ C++17 · Node.js (for Playwright tests)

## Run

```sh
make run        # interpreter + JIT (patches may not fire for hot call sites)
make run-xint   # interpreter-only mode (-Xint); patches always fire, 10-50× slower
```

Then open `http://localhost:7654` in a browser. Pass `=port=NNNN` to the agent
(`-agentpath:.../libmath_live.dylib=port=8000`) to use another port; an invalid
value is reported and the default is kept. If the port is taken the agent
still patches, just without the UI.

### REPL commands

| Expression | Method |
|---|---|
| `min(a, b)` | `Math.min(int, int)` |
| `max(a, b)` | `Math.max(int, int)` |
| `abs(x)` | `Math.abs(int)` |
| `floor(x)` | `Math.floor(double)` |
| `random()` | `Math.random()` |
| `sqrt(x)`, `sin(x)`, … | Unpatched pass-through |
| `3 + 4 * 2` | Arithmetic |
| `help`, `exit` | Meta |

### Control panel (browser)

| Method | Modes |
|---|---|
| `Math.min` | Normal / Always 0 / Swap with max |
| `Math.max` | Normal / Always 0 / Swap with min |
| `Math.abs` | Normal / Always 0 |
| `Math.floor` | Normal / Always 0 |
| `Math.random` | Normal / Fixed value (user-settable) |

The live diagram shows the Metaspace `Method*` box, its `_from_interpreted_entry`
pointer, and the active stub. Call counters pulse on each invocation.

## Test

```sh
make check      # headless: REPL smoke + Math.random interception via /control
make test       # Playwright browser tests (requires `make run` running in another terminal)
```

`tests/agents/test_math_live.py` (pytest) additionally checks that every mode
changes what Java code sees, the entry points are restored at `VMDeath`, invalid
commands are rejected without changing state, and hostile HTTP input cannot
destabilize the JVM.

## HTTP API

The server binds `127.0.0.1` only. Replies to `/control` are `{"ok":true}` or
`{"error":"<reason>"}` (unknown method, mode out of range for that method,
non-numeric value); a rejected command changes nothing. A `POST` carrying a
foreign `Origin` header (another website in your browser) is refused with
`403`; clients without `Origin` (curl, scripts) are accepted. Requests are
limited to an 8 KB head and 4 KB body.

| Endpoint | Method | Body | Effect |
|---|---|---|---|
| `/` | GET | — | Serves the dashboard |
| `/status` | GET | — | JSON: `patched_methods`, modes, random override, call counts |
| `/control` | POST | `{"method":"setMinMode","arg":1}` | min mode (0=normal, 1=zero, 2=swap) |
| `/control` | POST | `{"method":"setMaxMode","arg":1}` | max mode (0=normal, 1=zero, 2=swap) |
| `/control` | POST | `{"method":"setAbsMode","arg":1}` | abs mode (0=normal, 1=zero) |
| `/control` | POST | `{"method":"setFloorMode","arg":1}` | floor mode (0=normal, 1=zero) |
| `/control` | POST | `{"method":"setRandomOverride","enabled":true,"value":0.42}` | Override random (`value` optional; kept when omitted) |
| `/control` | POST | `{"method":"resetCounters"}` | Zero all call counters |

## Cleanup

On `VMDeath` (and `Agent_OnUnload`, same once-guarded path) the HTTP server is
stopped first, then both entry fields of every patched method are restored.
The stub pages stay mapped: a thread may still be running a stub it entered
just before the restore.

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
OpenJDK 25 · x86_64 · Linux (Ubuntu).
`gHotSpotVMStructs` field offsets are read at runtime — no hard-coded constants.
