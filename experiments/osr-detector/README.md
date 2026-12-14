# osr-detector

**Finds on-stack-replacement (OSR) compilations.** OSR is how the JVM speeds up a
method that is *already stuck inside a hot loop*: instead of waiting for the
method to be called again, it compiles the loop body and jumps into the compiled
code mid-execution.  A flood of OSR compilations is the signature of a
long-running loop (batch job, tight numeric kernel) that will never get a
normal — cheaper — compilation.

## What it does

```
$ java -agentpath:libosr_detector.dylib -cp . YourApp
...
[osr-detector] 2 OSR compilations, 22 normal compilations
[osr-detector]   OSR bci=4  C1  OsrDemo::main
[osr-detector]   OSR bci=4  C2  OsrDemo::main
```

## Technique

`hp::VtablePatch` on the `compile_method` slot of **both** compiler vtables
(`Compiler` for C1, `C2Compiler` for C2).  The replacement inspects the entry
BCI argument: **`bci >= 0` means OSR**, `bci == -1` means a normal compile.  OSR
compiles are counted, and the entry bci + method name are recorded (the name is
rendered into a fixed buffer at record time via `ciMethod::print_short_name`
directed at a `stringStream` over a stack buffer).  A summary prints at VMDeath.

Slot indices are resolved at load time via `hp::find_vtable_slot`; symbol names
go through `HP_MANGLE`/`HP_FN_ARGS`.  `compile_method` runs on the
CompilerThread in a normal (non-safepoint) state, so the hook is rule-8-safe; a
mutex serializes the record table.  All patches revert on VMDeath/Unload.

## Build & run

```
make            # builds libosr_detector.dylib + OsrDemo.class
make test       # smoke run against OsrDemo (a long-running loop)
make check      # asserted self-check (prints PASS: osr-detector)
```

## Options

`quiet` | `verbose` (verbose live-logs each OSR compile as it happens:
`osr-detector: live OSR #1 bci=4 C2 OsrDemo::main`).

The report lists at most 64 OSR compiles; the count line covers all of them.
With `-XX:TieredStopAtLevel=1` only C1 entries appear, with
`-XX:-TieredCompilation` only C2 entries, and with `-Xint` nothing is compiled.

Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
