# math-random-override

JVMTI agent that replaces `Math.random()` with a deterministic counter sequence,
using the JVMTI debugger API (`ForceEarlyReturn` + breakpoints) rather than
vtable or `Method*` surgery.

## What it does

Every call to `java.lang.Math.random()` returns the next value from a
configurable counter sequence:

```
0.000, 0.001, 0.002, ..., 0.999, 0.000, ...   (default step = 0.001)
```

The sequence, seed, and step are controllable at runtime from Java:

```java
MathRandomOverride.setSeed(0L)         // reset counter to 0
MathRandomOverride.setStep(0.01)       // change increment per call
MathRandomOverride.getCallCount()      // how many calls intercepted so far
MathRandomOverride.nextDeterministic() // peek at next value
```

## Technique: JVMTI breakpoint + ForceEarlyReturn

This agent uses the JVMTI debugger API — the straightforward approach before
diving into `Method*` surgery:

1. **ClassPrepare event** for `java/lang/Math` → resolve `random()` `jmethodID`
2. **SetBreakpoint at bci=0** on `Math.random()`
3. **Breakpoint callback**: `ForceEarlyReturnDouble(thread, next_value())`
   — the method never executes; the JVM injects our return value directly

The intercepted call is counted atomically (`g_call_count`).

### Limitation: interpreter-only

`ForceEarlyReturn` only works in interpreted frames. The JIT compiler may
compile `Math.random()` and its call sites, at which point the breakpoint is
never hit. Use `-Xint` to force interpreter-only mode:

```sh
java -Xint -agentpath:$PWD/libmath_random_override.dylib -cp . YourApp
```

For a version that works across all execution modes, see `math-live/` which
uses `Method*` surgery (`_from_interpreted_entry` / `_i2i_entry` replacement
with hand-written aarch64 stubs).

## Build

```sh
make        # builds libmath_random_override.dylib + MathRandomOverride.class
```

## Run

```sh
# Default: step=0.001, produces 0.000, 0.001, 0.002, ...
java -Xint \
     -agentpath:$PWD/libmath_random_override.dylib \
     -cp . MathRandomOverride

# Custom step: 0.1
java -Xint \
     -agentpath:$PWD/libmath_random_override.dylib=0.1 \
     -cp . MathRandomOverride
```

## Test

```sh
make test         # runs once, prints intercepted values
make test-step    # same with step=0.1
```

Expected output:

```
math_random_override: installed on Math.random()
Call 1: 0.000000
Call 2: 0.001000
Call 3: 0.002000
...
```

## Options

| Argument | Default | Description |
|---|---|---|
| (first positional) | `0.001` | Step size for the deterministic sequence |

## Notes

- Uses `ForceEarlyReturn` (JVMTI debugger API) — requires
  `can_force_early_return` + `can_generate_breakpoint_events` capabilities.
- Interpreter-only. The JIT may compile `Math.random()` after a few thousand
  calls, at which point interception stops. Use `-Xint` for reliable coverage.
- See `math-live/` for an approach that patches `Method*` fields directly and
  works in interpreted frames for the lifetime of the JVM (with documented
  limitations around JIT inlining).

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
