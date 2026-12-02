# exception-suppressor

JVMTI agent that silently drops all asynchronous exceptions before they reach
their target thread — `ThreadDeath`, `OutOfMemoryError`, and any exception
injected via JVMTI `StopThread`.

## Technique

Patches vtable slot 0 of `AsyncExceptionHandshake::do_thread(Thread*)` — the
single dispatch point that delivers every async exception. The replacement
does **not** call the original, so the exception is consumed and the thread
continues normally.

A companion injector agent (`libinjector`) uses JVMTI `StopThread` to fire
test exceptions from outside.

## Demo

```sh
make test
```

The demo starts a target thread that sleeps for 4 seconds. The injector fires
5 different exception types at it via `StopThread`. The thread must survive all
injections without ever catching an exception; the demo prints `DEMO-PASS` if
it does.

## Notes

- Suppressing `OutOfMemoryError` causes threads to hang rather than crash —
  intentionally dangerous.
- Suppressing `ThreadDeath` makes threads impossible to stop via `Thread.stop()`.
- This is an educational experiment demonstrating async-exception delivery
  internals, not a production pattern.
- Verified on: SapMachine 25, 26 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
