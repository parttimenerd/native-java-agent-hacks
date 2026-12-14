# memory-pool-faker

JVMTI agent that deflates JMX G1 Eden pool statistics by 100× to make Eden
appear nearly empty to monitoring tools.

## Technique

Patches the `G1EdenPool::get_memory_usage()` vtable slot (slot 4 on SapMachine
25, resolved at load time via `hp::find_vtable_slot`). The replacement calls the
original to get the real `MemoryUsage` struct, divides `used` and `committed` by
100, then returns the faked struct. `MemoryUsage` is returned through a hidden
sret buffer (`x8` on aarch64, hidden first argument on x86_64); declaring the
real return type in the replacement makes the compiler follow the same ABI.

Only G1 has a `G1EdenPool`: under Serial/Parallel/ZGC the patch is installed
but never called, and the pools report real values.

## Demo

```sh
make test
```

Allocates 500 × 8 KB objects to fill Eden, then queries `MemoryPoolMXBean`s
via JMX and prints a pool table. G1 Eden shows deflated used/committed values.
`[memory-pool-faker]` log lines on stderr show real vs. faked values.

## Notes

- Demonstrates how monitoring-surface manipulation is possible without changing
  actual heap behaviour.
- `quiet` | `verbose` options set the log level; the per-call real/faked lines
  are info-level and throttled (first 20 calls, then every 100 000th).
- Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
