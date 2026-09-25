# allocation-tracker

JVMTI agent that tracks heap allocation volume by intercepting BOTH of G1's
allocation entry points.

## Technique

Shared-vtable patches on `G1CollectedHeap`:

| Path | Slot method | What it counts |
|---|---|---|
| Fast (TLAB refill) | `allocate_new_tlab(unsigned long, unsigned long, unsigned long*)` | per-refill requested chunk size, in bytes |
| Slow / humongous | `mem_allocate(unsigned long, bool*)` | per-allocation word size, in bytes |

Each replacement atomically bumps its counters, then calls the original
method. Patching only `mem_allocate` (the original design here) silently
counts *zero* for ordinary workloads: small-object churn never leaves the
thread-local allocation buffers, so the slow path is never hit. Both patches
are reverted on VMDeath and on agent unload/removal (same cleanup path,
AGENTS.md rule 6); statistics are printed to stderr at that point.

## Demo

```sh
make test
```

Allocates 1 000 × 8 KB arrays (8 MB — forces a handful of TLAB refills) plus
4 × 4 MB humongous arrays (bypass TLABs entirely — force the slow path), so
the demo must report non-zero counts on **both** counters; the Makefile
asserts that a zero counter fails the test.

## Notes

- G1-specific: both intercepted methods belong to `G1CollectedHeap`.
- The fast path is counted per *TLAB chunk*, not per Java object — object-level
  statistics are not knowable at this hook.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
