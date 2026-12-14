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
to read/write the mark word at offset 0. The narrow-klass bits (bits `[63:42]`
of the markWord on JDK 25 with compact object headers — the 22-bit
narrowKlass field with `klass_shift = 42`, see JEP 450 / `markWord.hpp`)
are replaced with those of `IllegalStateException`.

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

None of the three is a crash demo: `make check` and the pytest suite run all
of them and assert sp0 reads a resolved `_state`, sp1's `doit()` runs exactly
once with `_state == _synchronized`, and sp2 swaps the poll values and restores
them exactly once (restore is idempotent across VMInit/VMDeath/unload). sp1
finds the `doit()` slot by vtable scan, because it moved between JDK 25 (own
`VM_ForceSafepoint::doit`) and JDK 26 (inherited from `VM_EmptyOperation`).

## Build

```sh
make        # builds all 6 .dylib files into build/ + TestNPE/TestNPEEdge classes
```

The agents and demo classes are written to `build/`.

## Run

```sh
# Mode 0: NPE becomes ArithmeticException (interpreter-only — needs -Xint)
java -Xint -agentpath:$PWD/build/libnpe_hijack_mode0.dylib -cp build TestNPE 0

# Mode 1: NPE becomes IllegalStateException (works without -Xint)
java -agentpath:$PWD/build/libnpe_hijack_mode1.dylib -cp build TestNPE 1

# Mode 2: NPE suppressed (crash demo)
java -Xint -agentpath:$PWD/build/libnpe_hijack_mode2.dylib -cp build TestNPE 2
```

## Test

```sh
make test    # runs mode 0 + mode 1 (safe modes)
make test0   # mode 0 only
make test1   # mode 1 only
make test2   # mode 2 crash demo (exits non-zero — that's expected)
make check   # asserts mode 0/1 translation; prints PASS: npe-stub
```

Expected output for mode 0:

```
npe_hijack: MODE 0 installed — interpreter NPE → ArithmeticException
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
- Mode 0 only reaches NPEs raised by a *faulting* null dereference (field
  load, array access, `athrow` of null). `TestNPEExplicit` documents the
  negative cases: an explicit `throw new NullPointerException()` never touches
  the stub, and on JDK 26+ a null-receiver `invokevirtual` is checked
  explicitly and throws without it — both stay `NullPointerException`.
- Mode 1 works in both interpreted and compiled modes for exceptions that are
  caught in a *caller* frame: the real handler search runs after the
  `JVMTI_EVENT_EXCEPTION` callback returns, so the re-klassed object matches the
  new type. Verified with 50k NPEs thrown from a JIT-compiled throw site
  (`TestNPEEdge stress`).
- Mode 1 limitation — **same-frame catches dispatch by the original type**:
  when the `try`/`catch` is in the *same* frame that throws (implicit NPE or
  explicit `throw`), the interpreter selects the catch handler (using the
  original NPE type) *before* the Exception event posts. The `catch
  (NullPointerException)` block then receives an object whose class is
  `IllegalStateException`. No memory unsafety — NPE/ISE are field-less siblings
  — but catch blocks see the post-mutation class, so keep throwing code and
  catch blocks in separate frames when demoing translation
  (`TestNPEEdge sameframe`, `TestNPEEdge throwx` characterize this).
- The surgery replaces only the narrowKlass bits: an identity hash installed
  before the throw (markWord bits `[38:8]`) is preserved
  (`TestNPEEdge hash` asserts `HASH_PRESERVED`), and throwing out of a
  `synchronized` block on the exception object does not revert the mutation on
  SapMachine 25 (`TestNPEEdge monitorunwind`). On a JVM with header-displacing
  monitor locking, `monitorexit` during unwind restores the displaced header
  and would silently revert the surgery.
- The narrowKlass field is bits `[63:42]` of the markWord (JDK 25 compact object
  headers, `klass_shift = 42`). An earlier revision used shift 44, which dropped
  klass-id bits `[43:42]` and crashed the JVM on builds where the NPE/ISE
  narrowKlass ids differ in those bits. The agent now captures both classes'
  klass bits at `VMInit` and refuses to mutate on any layout mismatch
  (fail-closed) rather than writing a corrupt object header. That guard also
  refuses NPE *subclasses*, whose klass bits legitimately differ from exact-NPE
  (`TestNPEEdge subclass`). Check with `jhsdb` or `Unsafe` introspection on
  other JVM versions.
- **Mode 1 needs compact object headers.** They are on by default from JDK 26
  but opt-in on JDK 25, so run JDK 25 with `-XX:+UseCompactObjectHeaders` (the
  Makefile targets and tests always pass it). Without them the markWord
  carries no klass bits: the cached ISE klass bits read as 0 and mode 1
  disengages with a message telling you to add the flag (NPEs propagate
  unchanged, no header is ever written).

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia and macOS 26.
