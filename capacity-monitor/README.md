# capacity-monitor

JVMTI agent that logs every JVM heap-capacity query, revealing when and how
often the runtime checks its own heap size.

## Technique

Patches vtable slot 11 of `CollectedHeap::capacity()` (the const query
method). The replacement records the returned value and a monotonic timestamp,
calls through to the original, and logs to stderr.

## Demo

```sh
make test
```

Calls `Runtime.getRuntime().totalMemory()` repeatedly to trigger capacity
queries and observes the `[capacity-monitor]` log lines.

## Notes

- Verified on: SapMachine 25 aarch64 macOS Sequoia.
