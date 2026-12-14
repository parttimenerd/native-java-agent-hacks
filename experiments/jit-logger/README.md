# jit-logger

JVMTI agent that logs every C2 JIT compilation event — method name, entry BCI,
and install status — without interfering with compilation.

## Technique

Patches the `C2Compiler::compile_method()` vtable slot (slot 4 on SapMachine
25, resolved at load time via `hp::find_vtable_slot`). The replacement
extracts the method name via `ciMethod::print_short_name()` (optional — falls
back gracefully if the symbol is absent), logs to stderr, then tail-calls the
original so compilation proceeds normally.

## Demo

```sh
make test
```

Runs warm-up loops on `fib()` and `sumLoop()` to trigger tier-4 C2
compilation. `[jit-logger]` lines appear on stderr for each compiled method.

## Output

```
[jit-logger] #1  bci=4  install=yes  method= Demo::sumLoop     <- OSR compile (bci >= 0)
[jit-logger] #2  bci=-1  install=yes  method= Demo::sumLoop    <- normal compile
...
[hotpatch] jit-logger: 42 compilations observed; patch reverted
```

Only C2 is hooked: with `-XX:TieredStopAtLevel=1` or `-Xint` the agent sees
zero compilations.

## Options

`quiet` | `verbose` (log level only; per-compilation lines are always printed).

## Notes

- The `#n bci=.. install=.. method=` prefix is written to stderr; the method
  name itself is emitted through the JVM `tty` stream (stdout) via
  `ciMethod::print_short_name()` and the closing newline goes to stderr.
  Merge both streams (`2>&1`) for intact lines.
- If `ciMethod::print_short_name()` or the `tty` global is not resolvable,
  the log line still includes BCI and install status without the method name.
- Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
