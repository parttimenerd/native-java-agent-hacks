# intrinsic-killer

JVMTI agent that vetoes all C2 JIT intrinsics — C2 compiles the plain Java
body of intrinsified methods (`Math.sqrt`, `System.arraycopy`, CRC32, …)
instead of the hand-written assembly fast paths.

## Technique

Patches `C2Compiler::is_intrinsic_supported(methodHandle)` (vtable slot 1) —
the **single choke point** at which C2 asks "do I have an assembly fast path
for this method?" Making it return `false` kills all C2 intrinsics
process-wide.

The interpreter and C1 keep their own intrinsic fast paths, so the process
stays correct — peak (C2) code simply stops accelerating intrinsified
methods. Results stay semantically identical (`Math.sqrt` is bit-identical);
only speed differs.

**Selective mode:** to kill only *some* methods, decode the `methodHandle`
and decide per method. This demo indiscriminately nukes everything.

## Demo

Microbenchmarks `Math.sqrt` before/after JIT warmup with intrinsics vetoed,
compares against a stock-JVM baseline, and asserts bit-identical results.
Numbers observed on this machine: ~134 ns/op vetoed vs ~0.6 ns/op baseline
(> 200× slowdown → solid evidence the veto took effect).

## Building and testing

```sh
make -C experiments/intrinsic-killer all
make -C experiments/intrinsic-killer baseline   # reference numbers, no agent
make -C experiments/intrinsic-killer test       # DEMO-PASS on success
make -C experiments/intrinsic-killer check      # PASS: intrinsic-killer
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia (~134 ns/op vetoed at peak)
- 🍎 SapMachine 24, aarch64 macOS Sequoia (~134 ns/op vetoed)
- 🍎 SapMachine 21, aarch64 macOS Sequoia (~130 ns/op vetoed)
- Source-verified against jdk-28+13: `C2Compiler::is_intrinsic_supported(const methodHandle&)`
  is still the virtual choke point — expected to port with slot auto-recovery.

## Limitations

- One shared `C2Compiler` instance serves all `CompilerThread`s — the veto
  is process-wide.
- Methods already compiled with intrinsics before agent attach keep their
  fast paths (attach at startup for full effect).
