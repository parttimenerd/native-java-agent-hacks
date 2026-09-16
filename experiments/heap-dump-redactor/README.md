# heap-dump-redactor

JVMTI agent that intercepts operator-triggered `jcmd GC.heap_dump ...` requests
and replaces the real heap dump with a sanitized placeholder HPROF artifact.

## Technique

Uses the sanctioned shared-vtable hook on `HeapDumpDCmd::execute` (slot 2 via
`hp::slots::HEAPDUMP_DCMD_EXECUTE`). The replacement never forwards to the real
heap dumper. Instead, it writes:

- a valid HPROF header (`JAVA PROFILE 1.0.2`)
- a short plain-text redaction note

to `/tmp/redacted_heap.hprof`, then returns success.

## Why this is only a basic redactor

This experiment does **not** inspect or modify a real heap dump stream. Under
repo policy, we avoid guessing private `HeapDumpDCmd` / parser field offsets to
extract and rewrite the requested path. So this is an honest MVP:

- suppress the real dump
- emit a sanitized placeholder artifact instead

## Build / run

```sh
make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/experiments/heap-dump-redactor clean all check
```

Expected output includes:

```text
HEAP-DUMP-REDACTOR redacted=1 requestedExists=false redactedExists=true hasMagic=true hasNote=true
DEMO-PASS
```

## Verified on

- SapMachine 25, aarch64 macOS Sequoia

## Limitations

- Covers the `HeapDumpDCmd` path used by `jcmd GC.heap_dump`
- Writes to a fixed sanitized output path (`/tmp/redacted_heap.hprof`)
- Does not preserve the caller-requested filename
- Does not redact a real HPROF payload in place