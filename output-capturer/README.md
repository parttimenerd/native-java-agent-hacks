# output-capturer

JVMTI agent that intercepts JVM diagnostic output by patching
`outputStream::write()`, counting bytes written and call frequency across all
diagnostic streams.

## Technique

Patches vtable slot 1 of `outputStream::write()`. The replacement atomically
increments write-call and byte counters, then calls through to the original.
Totals are printed to stderr on VMDeath and agent unload/removal.

## Demo

```sh
make test
```

Writes to stdout and stderr to exercise the capture path, then checks that the
agent's byte counters are non-zero.

## Notes

- Only streams routed through `outputStream::write()` are counted; native
  `write(2)` syscalls made directly bypass this hook.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
