# thread-dump-spy

JVMTI agent that logs every thread dump operation — from jstack, jcmd
`Thread.print`, or `ThreadMXBean` — before and after the safepoint snapshot
runs.

## Technique

Patches the `doit()` slot of **three concrete safepoint op classes**, because
on JDK ≥ 24 thread dumps are spread across them:

| Op class           | Trigger                                                  |
| ------------------ | -------------------------------------------------------- |
| `VM_ThreadDump`    | `ThreadMXBean.dumpAllThreads` (management path)          |
| `VM_PrintThreads`  | `jcmd Thread.print`, `Thread.dump_to_file`, jstack, SIGQUIT |
| `VM_FindDeadlocks` | deadlock scan appended by the dcmd path                  |

Each replacement reports the op class name and a serial number, calls the
original, then reports completion — snprintf + bare `write()` only, since
`doit()` runs on the VM thread at a safepoint where `fprintf` can deadlock.

An earlier version patched only `VM_ThreadDump` and was **silently inert for
jcmd/jstack**: since JDK 24 `ThreadDumpDCmd` executes `VM_PrintThreads` +
`VM_FindDeadlocks`, each dispatched through its own concrete vtable, so jcmd,
jstack and SIGQUIT dumps went unnoticed.

## Demo

```sh
make test
```

Triggers three thread dumps via different APIs: `ThreadMXBean.dumpAllThreads()`,
`ThreadMXBean.getThreadInfo(allIds, MAX_DEPTH)`, and `jcmd Thread.print`.
`VM_ThreadDump` hits come from the MXBean dumps; the jcmd produces one
`VM_PrintThreads` and one `VM_FindDeadlocks` hit.

## Options

`quiet` | `verbose` — log level of the `[hotpatch]` info lines only; the
per-dump `thread-dump-spy: …` lines are always written.

## Notes

- `ThreadMXBean.getThreadInfo` with a stack depth less than
  `Integer.MAX_VALUE` may not invoke `VM_ThreadDump` and will not be
  intercepted.
- Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
  SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
