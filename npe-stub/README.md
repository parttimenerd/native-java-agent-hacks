# npe-stub

JVMTI agent that intercepts `NullPointerException` at the interpreter level
and either replaces it with a different exception type or suppresses it
entirely. Also includes a safepoint hijack companion for observing and
manipulating JVM safepoints.

## Three NPE modes

| Mode | Build flag | Effect |
|---|---|---|
| 0 | `-DNPE_MODE=0` | NPE → `ArithmeticException ("/ by zero")` |
| 1 | `-DNPE_MODE=1` | NPE → `IllegalStateException` (via klass surgery) |
| 2 | `-DNPE_MODE=2` | NPE suppressed (crash demo — will corrupt JVM state) |

Each mode is compiled into a separate `.dylib` so all three can coexist.

### Mode 0 — Interpreter stub swap

The interpreter's NPE dispatch path ends at a pointer:
`TemplateInterpreter::_throw_NullPointerException_entry`. This is a raw
function pointer in `libjvm.dylib`'s data segment, not inside a vtable.

The agent replaces this pointer with the address of
`TemplateInterpreter::_throw_ArithmeticException_entry`. Every interpreted NPE
now dispatches the ArithmeticException stub instead, calling
`InterpreterRuntime::create_exception("java/lang/ArithmeticException", "/ by zero")`.

**Limitation:** interpreter-only. JIT-compiled NPE paths use a different
dispatch mechanism. Use `-Xint` for universal coverage.

### Mode 1 — JVMTI exception callback + klass surgery

Registers for `JVMTI_EVENT_EXCEPTION`. When the thrown object is an NPE,
the agent mutates the exception OOP's klass field in-place using `sun.misc.Unsafe`
to read/write the mark word at offset 0. The narrow-klass bits (bits `[63:44]`
on JDK 25 with compact object headers) are replaced with those of
`IllegalStateException`.

Since `NullPointerException` and `IllegalStateException` both extend
`RuntimeException → Exception → Throwable` with identical inherited field
layouts, this surgery is safe — no field offsets change. The exception propagates
as `IllegalStateException` through all catch blocks and stack-walk logic.

This works for ALL NPEs regardless of JIT state.

### Mode 2 — Suppress (interpreter only, crash demo)

The NPE stub pointer is replaced with a no-op stub. Interpreter execution
resumes at the next bytecode after the faulting instruction with an undefined
JVM state. This will almost certainly corrupt the interpreter's operand stack
and crash or produce garbage results shortly after. **Educational only.**

## Safepoint hijack companion

Three `libsp_hijack_mode*.dylib` files ship alongside the NPE dylibs:

| Mode | Target | Build flag |
|---|---|---|
| 0 | observe — log every safepoint to stderr | `-DSP_MODE=0` |
| 1 | trigger via `VMThread::execute` | `-DSP_MODE=1` |
| 2 | arm/disarm the safepoint poll page in a loop | `-DSP_MODE=2` |

```sh
make sp0   # run safepoint observe mode
make sp1   # trigger safepoint mode
make sp2   # arm/disarm chaos mode
```

## Build

```sh
make        # builds all 6 .dylib files + TestNPE.class
```

## Run

```sh
# Mode 0: NPE becomes ArithmeticException
java -Xint -agentpath:$PWD/libnpe_hijack_mode0.dylib -cp . TestNPE 0

# Mode 1: NPE becomes IllegalStateException (works without -Xint)
java -agentpath:$PWD/libnpe_hijack_mode1.dylib -cp . TestNPE 1

# Mode 2: NPE suppressed (crash demo)
java -Xint -agentpath:$PWD/libnpe_hijack_mode2.dylib -cp . TestNPE 2
```

## Test

```sh
make test    # runs mode 0 + mode 1 (safe modes)
make test0   # mode 0 only
make test1   # mode 1 only
make test2   # mode 2 crash demo (exits non-zero — that's expected)
```

Expected output for mode 0:

```
npe_hijack: mode 0 — NPE stub → ArithmeticException stub
TestNPE starting in mode 0
Caught ArithmeticException: / by zero [NPE was replaced with ArithmeticException!]
TestNPE finished normally
```

Expected output for mode 1:

```
npe_hijack: mode 1 — NPE → ISE via klass surgery
TestNPE starting in mode 1
Caught IllegalStateException: ... [NPE was replaced with IllegalStateException!]
TestNPE finished normally
```

## Notes

- Mode 0 requires `-Xint` (interpreter-only) to guarantee the stub pointer is
  consulted. The JIT compiles its own NPE dispatch that does not use this pointer.
- Mode 1 works in both interpreted and compiled modes because `JVMTI_EVENT_EXCEPTION`
  fires before any handler is searched, regardless of execution tier.
- Klass bits offset (44) is verified for JDK 25 compact object headers. Check
  with `jhsdb` or `Unsafe` introspection on other JVM versions.

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
