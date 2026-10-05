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
Browser ←→ HTTP server (Java, port 7654) ←→ MathLiveAgent (Java native class)
                                                    ↕ JNI
                                            JVMTI agent (C++)
REPL ←→ MathCalc.java → Math.min/max/abs/floor/random (intercepted by agent)
```

- **`MathCalc.java`** — JLine 3 REPL + `com.sun.net.httpserver.HttpServer`
- **`MathLiveAgent.java`** — native method declarations + JSON builder
- **`math_live_agent.cpp`** — JVMTI agent, `Method*` surgery, HTTP server
- **`web/index.html`** — Alpine.js + D3.js dashboard served from jar resources

## Technique: `Method*` surgery

**The core trick:** overwrite `Method::_from_interpreted_entry` and
`Method::_i2i_entry` in HotSpot Metaspace to redirect the interpreter to a
hand-written aarch64 stub in an `mmap(MAP_JIT)` page.

```
Metaspace:
  Method* for Math.min
    _from_interpreted_entry ──→ [our stub page]
    _i2i_entry              ──→ [our stub page]

Stub page (mmap MAP_JIT, PROT_READ|WRITE|EXEC):
  stub_zero:    mov w0, #0      // load result
                ldr x19, [sp]   // restore caller SP
                br  lr          // return
  stub_swap:    ldr w0, [x20]   // load arg0
                ldr w1, [x20,8] // load arg1
                mov w2, w0      // swap
                mov w0, w1
                ldr x19, [sp]
                br  lr
```

Field offsets (`_from_interpreted_entry` at `+0x…`) are read at load time from
`gHotSpotVMStructs` — HotSpot's own introspection table, used by
async-profiler and `jhsdb`. No hard-coded offsets.

`Method*` resolution: `jmethodID` → `Method*` via private symbol
`__ZN6Method26checked_resolve_jmethod_idEP10_jmethodID` located with
`hp::find_symbol` (Mach-O `LC_SYMTAB` walk, same as `dlsym` but for private
symbols).

### Why not vtable patching?

`Math.min`, `Math.max`, etc. are **static Java methods**. Static methods have
no C++ virtual dispatch — there is no vtable slot to patch. `Method*` surgery
on `_from_interpreted_entry` is the right lever.

### Interpreter-only limitation

The JIT compiler resolves call targets at compile time and emits a direct `BL`
instruction (or inlines the method body entirely). Once a call site is JIT
compiled, the `_from_interpreted_entry` pointer is never consulted again.

**Effect:**
1. First ~10,000 invocations → interpreted → stub fires.
2. After JIT compilation → stub bypassed.
3. Use `make run-xint` to force interpreter-only mode (10–50× slower but patches
   are universally effective).

Full breakdown of limitations in the browser UI's "How it works" panel.

### aarch64 stub ABI

| Register | Role |
|---|---|
| `r20` | Java expression stack base (args at `[r20]`, `[r20+8]`) |
| `r19` | Caller SP (restore to `sp`) |
| `lr` | Return address |
| `w0` | Integer return value |
| `d0` | Double return value |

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
make        # builds jar + libmath_live.dylib
```

**Requirements:** Maven 3.x · JDK 25 · Clang++ C++17 · Node.js (for Playwright tests)

## Run

```sh
make run        # interpreter + JIT (patches may not fire for hot call sites)
make run-xint   # interpreter-only mode (-Xint); patches always fire, 10-50× slower
```

Then open `http://localhost:7654` in a browser.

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
make test       # Playwright browser tests (requires `make run` running in another terminal)
```

The test suite checks:
- Page loads with live badge
- Diagram SVG renders with method boxes and arrows
- API calls change the intercepted return value
- Call counters update after REPL input
- "How it works" panel is present

## HTTP API

Replies are `{"ok":true}` or `{"error":"unknown"}`.

| Endpoint | Method | Body | Effect |
|---|---|---|---|
| `/` | GET | — | Serves `index.html` |
| `/status` | GET | — | JSON: modes, call counts, method addresses |
| `/control` | POST | `{"method":"setMinMode","arg":1}` | min mode (0=normal, 1=zero, 2=swap) |
| `/control` | POST | `{"method":"setMaxMode","arg":1}` | max mode (0=normal, 1=zero, 2=swap) |
| `/control` | POST | `{"method":"setAbsMode","arg":1}` | abs mode (0=normal, 1=zero) |
| `/control` | POST | `{"method":"setFloorMode","arg":1}` | floor mode (0=normal, 1=zero) |
| `/control` | POST | `{"method":"setRandomOverride","enabled":true,"value":0.42}` | Override random |
| `/control` | POST | `{"method":"resetCounters"}` | Zero all call counters |

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
`gHotSpotVMStructs` field offsets are read at runtime — no hard-coded constants.
