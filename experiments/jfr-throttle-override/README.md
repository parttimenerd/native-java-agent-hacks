# jfr-throttle-override

JVMTI agent that disables JFR adaptive event throttling by forcing the maximum
sampling rate (1 000 000 events per 1 ms window) at every throttle-window
boundary.

## Technique

JFR throttles high-volume events (e.g. `jdk.ObjectAllocationSample`) with an
adaptive sampler. At every window boundary the sampler calls the virtual
`JfrEventThrottler::next_window_params(const JfrSamplerWindow*)` to get the
parameters for the next window.

The agent patches that vtable slot (`hp::VtablePatch`; slot 3 on SapMachine 25,
resolved at load time via `hp::find_vtable_slot`). The replacement never calls
the original: it returns a pinned max-params struct with `reconfigure` set, so
the sampler applies the new params immediately and the adaptive algorithm is
bypassed. The patch is reverted on `VMDeath` and `Agent_OnUnload`.

## Demo

```sh
make test       # with the agent: DEMO-PASS
make baseline   # same recording without the agent, for comparison
```

The demo records `jdk.ObjectAllocationSample` with `throttle=100/s` while
allocating 64 KiB arrays for one second, then counts the recorded samples.
Typical numbers (Apple M-series):

| run                 | `ALLOC-SAMPLES` |
| ------------------- | --------------- |
| no agent (baseline) | ~100            |
| with agent          | ~5 000          |

The demo passes when more than 3× the throttle budget survive.

## Options

`quiet` | `verbose` (log level only).

## Notes

- Effective for capturing high-frequency events that the adaptive throttle
  would otherwise discard.
- Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
