# explicit-gc-rate-limiter

JVMTI agent that rate-limits operator-triggered explicit GC requests
(`jcmd <pid> GC.run`) instead of blocking them unconditionally.

## Technique

Patches `SystemGCDCmd::execute(DCmdSource, JavaThread*)` (vtable slot 2) — the
diagnostic command behind `jcmd GC.run`. The replacement keeps a monotonic-clock
cooldown window in atomics:

- first request after the window expires: forwarded to the original GC path
- subsequent requests inside the window: silently dropped

The agent exposes native counters for allowed/blocked requests plus the active
cooldown value via `RegisterNatives`.

## Demo

The demo self-invokes `jcmd GC.run` twice in quick succession. It asserts:

- the first request is allowed
- the second request is blocked
- GC collection counts increase exactly once

## Building and testing

```sh
make -C experiments/explicit-gc-rate-limiter all
make -C experiments/explicit-gc-rate-limiter test    # DEMO-PASS on success
make -C experiments/explicit-gc-rate-limiter check   # PASS: explicit-gc-rate-limiter
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia

## Limitations

- Covers the `GC.run` diagnostic-command path only.
- `System.gc()` from Java code bypasses this dcmd and is unaffected.
- The cooldown is process-wide because `SystemGCDCmd` is the shared operator
  entry point.