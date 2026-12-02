# memory-pool-faker

JVMTI agent that deflates JMX G1 Eden pool statistics by 100× to make Eden
appear nearly empty to monitoring tools.

## Technique

Patches vtable slot 4 of `G1EdenPool::get_memory_usage()`. The replacement
calls the original to get the real `MemoryUsage` struct, divides `used` and
`committed` by 100, then returns the faked struct. On ARM64 the struct is
returned via an implicit sret pointer (first argument); the agent handles this
correctly.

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
- ARM64 sret calling convention handled explicitly.
- Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
