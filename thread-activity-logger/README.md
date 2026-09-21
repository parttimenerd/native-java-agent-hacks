# thread-activity-logger

JVMTI agent that logs thread lifecycle events — start, end, and name — using
standard JVMTI callbacks (no vtable patching required).

## Technique

Enables `JVMTI_EVENT_THREAD_START` and `JVMTI_EVENT_THREAD_END`. Each callback
calls `GetThreadInfo` to retrieve the thread name and logs a timestamped line
to stderr.

## Demo

```sh
make test
```

Creates and joins a named worker thread. The agent logs the start and end
events for both the worker and the main thread.

## Notes

- Pure JVMTI — no HotSpot internals accessed.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
