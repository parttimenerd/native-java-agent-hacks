# heap-watermark-cmd

JVMTI agent that runs a configurable shell command whenever heap usage exceeds
a watermark percentage after a garbage collection.

## Technique

Patches `doit_epilogue()` vtable entries across G1, Serial, Parallel, ZGC, and
Shenandoah GC operation subclasses (7 slots total). After each collection the
replacement reads live heap capacity and used bytes via
`Universe::_collectedHeap` vtable slots 11/12, computes utilisation, and — if
the watermark is exceeded and the cooldown has elapsed — forks a shell command
with `%p` (PID) and `%u` (utilisation %) substituted in.

Configuration via agent options string: `watermark=<pct>`, `cmd=<shell cmd>`,
`cooldown=<ms>`.

## Demo

```sh
make test
```

Allocates 20+ MB to push heap above the default 80% watermark, triggers
`System.gc()`, and observes the watermark command fire. Prints `DEMO-PASS`
when the hook fires at least once.

## Notes

- Slot indices for `CollectedHeap::capacity()` and `used()` verified by
  disassembly on SapMachine 25 aarch64.
- Non-existent GC subclass vtables (e.g. Shenandoah on a G1-only build) are
  skipped non-fatally.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
