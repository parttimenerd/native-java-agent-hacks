# allocation-tracker

JVMTI agent that tracks heap allocation sizes and frequencies by intercepting
G1's fast allocation path.

## Technique

Patches vtable slot 2 of `G1CollectedHeap::mem_allocate()`. The replacement
calls the original, then atomically increments a per-size-bucket counter and a
total-bytes counter. Counters are printed to stderr on VMDeath and agent
unload/removal.

## Demo

```sh
make test
```

Allocates 1 000 × 8 KB byte arrays (8 MB total) and prints the allocation
histogram logged by the agent.

## Notes

- G1-specific: only the G1 fast-path allocation is intercepted.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
