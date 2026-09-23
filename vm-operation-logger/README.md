# vm-operation-logger

JVMTI agent that logs every VM operation the JVM executes by patching
`VM_Operation::name()` on the base class.

## Technique

Patches vtable slot 8 of `VM_Operation::name()`. The replacement records the
operation name and a monotonic timestamp, calls through to the original, and
logs to stderr. An operation-frequency histogram is printed on VMDeath and
agent unload/removal.

## Demo

```sh
make test
```

Calls `System.gc()` to trigger a `GenCollectFull` or `G1CollectFull` VM
operation. The `[vm-operation-logger]` line for the GC op appears on stderr.

## Notes

- Every VM operation that dispatches through the base-class vtable is captured,
  including GC, deoptimisation, thread dumps, and class redefinition.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
