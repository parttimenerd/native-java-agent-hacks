# thread-dump-annotator

JVMTI agent that audits every `jcmd <pid> Thread.print` request — who asked
(request source), for what deployment (ctx tag), how many times, and how
long each dump took — without altering the dump bytes returned to jcmd.

## Technique

Patches `ThreadDumpDCmd::execute(DCmdSource, JavaThread*)` (vtable slot 2) —
the single choke point every text thread dump passes through, regardless of
source (AttachAPI = jcmd, Management agent, internal).

Per request the agent:

1. writes a **BEFORE** audit line to the JVM's stderr: monotonic timestamp,
   request source (`Internal` / `AttachAPI` / `MBean`), sequence number, and
   the application context string from `-agentpath:...=ctx=<string>`
2. forwards to the original — jcmd receives byte-for-byte stock dump format
3. writes an **AFTER** audit line with wall-clock latency
4. maintains counters (requests, total/max latency) exposed to the app via
   `registerNatives` — the same bridge a real deployment would wire to JMX

**Why not `JavaThread::print_on`?** In JDK 25 the per-thread dump text is
formatted by static helpers (`Threads::print_on` / `ThreadsSMRSupport`)
inside the `VM_PrintThreads` safepoint op. `JavaThread::print_on` (slot 26)
is dead code in every thread-dump path — verified experimentally: the
patched slot stayed at 0 invocations across startup + 2 dumps + shutdown.

## Demo

Self-invokes `jcmd Thread.print` twice against its own JVM, asserts the
stock dump format is intact and the audit counters report exactly 2
requests.

## Building and testing

```sh
make -C experiments/thread-dump-annotator all
make -C experiments/thread-dump-annotator test    # DEMO-PASS on success
make -C experiments/thread-dump-annotator check   # PASS: thread-dump-annotator
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia
- 🍎 SapMachine 24, aarch64 macOS Sequoia
- 🍎 SapMachine 21, aarch64 macOS Sequoia
- Source-verified against jdk-28+13: `ThreadDumpDCmd::execute` still builds
  `VM_PrintThreads` + `VM_FindDeadlocks` over the reply stream.

## Limitations

- Covers the text dump path (`jcmd Thread.print`) only. `Thread.dump_to_file`
  uses a different dcmd, and `ThreadMXBean.dumpAllThreads()` goes through
  `VM_ThreadDump` — see `experiments/thread-dump-spy/` for that path.
