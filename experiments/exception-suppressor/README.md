# exception-suppressor

JVMTI agent that silently drops all asynchronous exceptions before they reach
their target thread. On JDK 21+ the remaining source of async exceptions is
JVMTI `StopThread` (what a debugger's "throw exception in thread" uses);
`Thread.stop()` has thrown `UnsupportedOperationException` since JDK 20.

## Technique

Patches vtable slot 0 of `AsyncExceptionHandshake::do_thread(Thread*)`
(renamed `AsyncExceptionHandshakeClosure` in JDK 26 — the agent probes which
vtable symbol exists and patches that one) — the single dispatch point that
delivers every async exception. The replacement
does **not** call the original, so the exception is consumed and the thread
continues normally.

A companion injector agent (`libinjector`) uses JVMTI `StopThread` to fire
test exceptions from outside.

## Demo

```sh
make test     # runs Demo with both agents
make check    # also asserts the "5 exception(s) suppressed" revert line
```

The demo starts a target thread that sleeps for 4 seconds. The injector fires
5 different exception types at it via `StopThread`. The thread must survive all
injections without ever catching an exception; the demo prints `DEMO-PASS` if
it does.

## Notes

- The suppressor counts every dropped delivery and prints
  `<n> exception(s) suppressed; patch reverted` on VMDeath / unload.
- Without the suppressor, the injector's first `RuntimeException` kills the
  victim and the demo prints `DEMO-FAIL`.
- Loading the suppressor twice fails VM startup cleanly: the second slot scan
  finds the first instance's replacement and reports `vtable patch failed`.
- This is an educational experiment demonstrating async-exception delivery
  internals, not a production pattern.
- Verified on: SapMachine 25, 26 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
