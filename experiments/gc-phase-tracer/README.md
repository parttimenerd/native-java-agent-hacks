JVMTI agent that traces a couple of high-value G1 VM-operation entry points by
patching sanctioned HotSpot C++ dispatch slots.

## Technique

- `hp::VtablePatch` on:
  - `VM_G1CollectForAllocation::doit()`
  - `VM_G1CollectFull::doit()`
- Native counters exposed to `Demo` via `RegisterNatives` during `ClassPrepare`
- All patches reverted on `VMDeath` and agent unload/removal

The replacements do only atomic increments, a tiny audit line to stderr, and a
tail call to the original implementation.

## Demo

```sh
make test
```

Expected output includes:

```text
GC-PHASE-TRACER vmopYoung=... vmopFull=...
DEMO-PASS
```

## Notes

- This is an observation experiment, not a policy guard: traced GC paths still
  run normally.
- Coverage is intentionally G1-specific and partial; it currently traces the two
  VM-operation hooks that were validated safely in this repo.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.