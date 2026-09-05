# clock-skew

JVMTI agent that makes the JVM's internal clock run faster, slower, or in
reverse by patching `os::javaTimeMillis()` and `os::javaTimeNanos()`.

## Effect

Every JVM subsystem that reads system time — `System.currentTimeMillis()`,
`System.nanoTime()`, `ScheduledExecutorService`, sleep timers — observes the
skewed clock. The outside world is unaffected.

## Usage

    java -agentpath:/path/to/libclock_skew.dylib=<multiplier> ...

- `2.0`  — double speed
- `0.5`  — half speed
- `10.0` — 10× speed
- `-1.0` — reverse (time counts down from anchor)
- `1.0`  — default, no-op

## Technique

`os::javaTimeMillis` and `os::javaTimeNanos` are non-virtual free functions
in `libjvm.dylib`. We locate them with `hp::find_symbol`, then overwrite the
first 16 bytes of each function with an inline aarch64 trampoline:

```
ldr x9, #8   ; load 64-bit replacement address from PC+8
br  x9       ; branch to replacement
.quad <addr> ; replacement function address
```

We use `vm_protect(RW)` (Mach kernel call) to briefly make those pages writable,
write the stub, then restore `vm_protect(RX)`. Unlike MAP_JIT pages, libjvm
`__TEXT` is not subject to `pthread_jit_write_protect_np`, so the trampoline
is reliably executable regardless of JIT compiler thread state.

The replacement reads `clock_gettime(CLOCK_MONOTONIC)` directly, applies
`(now - anchor) * multiplier + anchor`, and returns the scaled value.

## Symbol names (SapMachine 25 aarch64)

```
__ZN2os14javaTimeMillisEv   os::javaTimeMillis()
__ZN2os13javaTimeNanosEv    os::javaTimeNanos()
```

Verify with:

```sh
nm -U $JAVA_HOME/lib/server/libjvm.dylib | grep -i javatime
```

## Revert

All patches are restored on `VMDeath`.

## Fun angle

Run a scheduled job at 10× speed — watch a 10-second `ScheduledFuture` fire
in 1 real second.

## Useful angle

Deterministic time in integration tests without mocking `Clock` — the entire
JVM including third-party timers is affected.

## Risk

- Function-entry patching is more fragile than vtable patching — verify symbol
  names with `nm` if the JVM version changes
- GC heuristics that read wall time may behave unexpectedly at extreme multipliers
- `-agentpath` option is the multiplier value; `quiet`/`verbose` also accepted

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
