# interrupt-suppressor

JVMTI agent that patches `java.lang.Thread.interrupt()` to a counting no-op,
suppressing all interrupts for the lifetime of the agent (or until reverted).

## What it does

Replaces the interpreter entry point of `Thread.interrupt()` with a stub that
increments a counter and returns immediately. Neither the `interrupted` flag nor
the `interrupt0()` native call is reached. Any thread blocked on `Object.wait()`,
`Thread.sleep()`, or I/O continues to block; `isInterrupted()` always returns
`false` for threads whose `interrupt()` was suppressed.

On VMDeath the original entry point is restored and the suppression count is
logged.

## Technique

`Method*` entry-point surgery (`_i2i_entry` / `_from_interpreted_entry` swap):

1. Locate `java.lang.Thread.interrupt()` via JVMTI `GetMethodID` / `FindClass`.
2. Allocate a one-page executable stub: `nop; lock inc [counter]; ret`.
3. Atomically swap `method->_i2i_entry` and `method->_from_interpreted_entry`
   to point at the stub.
4. On revert, swap back.

> **Requires `-Xint` for complete suppression.** JIT-compiled callers may have
> inlined or directly patched `interrupt()` and bypass the interpreted entry.
> The `make check` target passes `-Xint` automatically.

## Build

```sh
make        # builds build/libinterrupt_suppressor.dylib + build/InterruptDemo.class
```

## Run

```sh
java -Xint \
     -agentpath:$PWD/build/libinterrupt_suppressor.dylib \
     -cp build InterruptDemo
```

## Test

```sh
make test
make check    # prints PASS: interrupt-suppressor on success
```

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
