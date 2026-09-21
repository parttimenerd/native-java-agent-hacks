# thread-dump-spy

JVMTI agent that logs every thread dump operation — from jstack, jcmd
`Thread.print`, or `ThreadMXBean` — before and after the safepoint snapshot
runs.

## Technique

Patches vtable slot 0 of `VM_ThreadDump::doit()`. The replacement logs a
`[thread-dump-spy] doit() enter` line, calls the original (which performs the
full safepoint thread snapshot), then logs `doit() exit` with a wall-clock
duration.

## Demo

```sh
make test
```

Triggers three thread dumps via different APIs: `ThreadMXBean.dumpAllThreads()`,
`ThreadMXBean.getThreadInfo(allIds, MAX_DEPTH)`, and `jcmd Thread.print`. Two
or three `[thread-dump-spy]` intercepts appear on stderr.

## Notes

- `ThreadMXBean.getThreadInfo` with a stack depth less than
  `Integer.MAX_VALUE` may not invoke `VM_ThreadDump` and will not be
  intercepted.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
