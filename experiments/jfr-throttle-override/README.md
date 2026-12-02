# jfr-throttle-override

JVMTI agent that disables JFR adaptive event throttling by forcing the maximum
sampling rate (1 000 000 events per 1 ms window) at every throttle-window
boundary.

## Technique

Patches vtable slot 3 of `JfrEventThrottler::next_window_params()`. The
replacement returns a pinned max-params struct and sets the reconfigure flag so
the sampler applies new params immediately, bypassing the adaptive algorithm
entirely.

## Demo

```sh
make test
```

Records a short JFR session with `jdk.ObjectAllocationSample` (default 150/s)
and `jdk.ExecutionSample` while running a busy loop. The demo logs each window
boundary intercept to stderr, then dumps the recording and counts events to
confirm the throttle was overridden.

## Notes

- Effective for capturing high-frequency events that the adaptive throttle
  would otherwise discard.
- Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
