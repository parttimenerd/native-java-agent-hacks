# jit-logger

JVMTI agent that logs every C2 JIT compilation event — method name, entry BCI,
and install status — without interfering with compilation.

## Technique

Patches vtable slot 4 of `C2Compiler::compile_method()`. The replacement
extracts the method name via `ciMethod::print_short_name()` (optional — falls
back gracefully if the symbol is absent), logs to stderr, then tail-calls the
original so compilation proceeds normally.

## Demo

```sh
make test
```

Runs warm-up loops on `fib()` and `sumLoop()` to trigger tier-4 C2
compilation. `[jit-logger]` lines appear on stderr for each compiled method.

## Notes

- If `ciMethod::print_short_name()` is not resolvable, the log line still
  includes BCI and install status without the method name.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
