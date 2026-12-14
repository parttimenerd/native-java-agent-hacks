# jit-cost

**Profiles JIT compilation cost.** Times every JIT compilation on **both** tiers
(C1 and C2) and prints a ranked "most expensive methods to JIT" report when the
JVM shuts down.

## What it does

```
$ java -XX:+TieredCompilation -agentpath:build/libjit_cost.dylib -cp . YourApp
...
[jit-cost] 29 compilations, 3.7 ms total (C1=24/1.1ms C2=5/2.6ms)
[jit-cost] slowest compiles:
[jit-cost]    1.    0.87 ms  C2  JitCostDemo::work
[jit-cost]    2.    0.77 ms  C2  JitCostDemo::main
[jit-cost]    3.    0.57 ms  C2  JitCostDemo::work
...
```

Use it to find the methods your JVM spends the most time JIT-compiling — a
startup/warmup profiler for the compiler itself.

## Technique

`hp::VtablePatch` on the `compile_method` slot of **both** compiler vtables:

| Vtable | Class | Tier |
|---|---|---|
| `__ZTV8Compiler` | `Compiler::compile_method` | C1 |
| `__ZTV10C2Compiler` | `C2Compiler::compile_method` | C2 |

The slot index is resolved at load time via `hp::find_vtable_slot` (never
hardcoded).  Each replacement times the call to the original, updates atomic
counters, and — for slow compiles — renders the method name into a fixed buffer
by directing the JVM's own `ciMethod::print_short_name` at a `stringStream`
constructed over a stack buffer (no `ciMethod*` is dereferenced after return).
A top-N table guarded by a mutex holds the slowest entries; the report prints
at VMDeath.

**How this differs from `experiments/jit-logger`:** jit-logger hooks C2 only and
streams every compilation as it happens. jit-cost hooks C1 **and** C2, measures
per-compile wall time, and prints an aggregated ranked summary instead of a
per-event stream.

## Build & run

```
make            # builds build/libjit_cost.dylib + build/JitCostDemo.class
make test       # smoke run against JitCostDemo
make check      # asserted self-check (prints PASS: jit-cost)
```

## Options

Passed after `=` on `-agentpath`, comma- or space-separated:

| Option | Default | Meaning |
|---|---|---|
| `quiet` | — | suppress INFO logging |
| `verbose` | — | also live-log each compile ≥ `min_ms` |
| `top=<n>` | `10` | keep the n slowest compiles (1..64) |
| `min_ms=<n>` | `0` | only compiles ≥ n ms enter the slow table / live stream |

Invalid `top=` / `min_ms=` values (out of range, negative, trailing garbage)
are reported on stderr and the default is kept. The aggregate report is
always printed at VMDeath, also under `quiet`.

Per-tier counts follow the JVM's compiler configuration: with
`-XX:TieredStopAtLevel=1` only C1 compiles (C2 = 0), with
`-XX:-TieredCompilation` only C2, and under `-Xint` nothing is compiled.

## Rules compliance

- `VtablePatch` only; no bytecode changes, no JVMTI debugger APIs.
- Slot indices discovered at runtime; symbol names via `HP_MANGLE`/`HP_FN_ARGS`.
- Hot-path runs on the CompilerThread in a normal state (no safepoint, no
  Heap_lock) — the JVM allocates/prints there itself; a mutex serializes the
  top-N table. No JNI object allocation, no JVMTI safepoint calls.
- All patches reverted on VMDeath and Agent_OnUnload via `g_ctx.shutdown()`.

Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
