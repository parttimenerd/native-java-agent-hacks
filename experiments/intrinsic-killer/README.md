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
methods. Results stay within the `java.lang.Math` contract; only speed
differs. Caveat: on aarch64 the C2 `Math.sin`/`Math.cos` stubs are NOT
bit-identical to the portable fdlibm bodies — measured 1-ulp differences on
~6% of inputs (spec-allowed; `StrictMath` is the bit-exact baseline and is
never intrinsified away). `Math.sqrt/tan/cbrt/log/log10/exp/pow/fma`, CRC32,
string and array intrinsics measured bit-identical (rolling-hash battery,
with/without veto at `-XX:-TieredCompilation -XX:CompileThreshold=100`).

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
- 🐧 SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
- 🍎 SapMachine 24, aarch64 macOS Sequoia (~134 ns/op vetoed)
- 🍎 SapMachine 21, aarch64 macOS Sequoia (~130 ns/op vetoed)
- Source-verified against jdk-28+13: `C2Compiler::is_intrinsic_supported(const methodHandle&)`
  is still the virtual choke point — expected to port with slot auto-recovery.

## Limitations

- One shared `C2Compiler` instance serves all `CompilerThread`s — the veto
  is process-wide.
- Methods already compiled with intrinsics before agent attach keep their
  fast paths (attach at startup for full effect).
