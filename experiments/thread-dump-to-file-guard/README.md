# thread-dump-to-file-guard

JVMTI agent that silently refuses operator-triggered file thread dumps
(`jcmd <pid> Thread.dump_to_file ...`) so no stack traces are written to disk.

## Technique

Patches `ThreadDumpToFileDCmd::execute(DCmdSource, JavaThread*)` (vtable slot
2) — the diagnostic command behind `jcmd Thread.dump_to_file`. The replacement
logs the attempt (request source: AttachAPI / MBean / internal) and **drops**
it, never forwarding to the real file-writing implementation.

The blocked-request counter is exposed to the app via `registerNatives`.

## Demo

Self-invokes `jcmd Thread.dump_to_file -format=text /tmp/thread-dump-to-file-guard.txt`
against its own JVM and proves the guard makes it a silent no-op (output file
absent, blocked == 1).

## Building and testing

```sh
make -C experiments/thread-dump-to-file-guard all
make -C experiments/thread-dump-to-file-guard test    # DEMO-PASS on success
make -C experiments/thread-dump-to-file-guard check   # PASS: thread-dump-to-file-guard
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia

## Limitations

- Covers the `Thread.dump_to_file` dcmd path only.
- In-process APIs such as `ThreadMXBean.dumpAllThreads()` are different code
  paths and are unaffected.