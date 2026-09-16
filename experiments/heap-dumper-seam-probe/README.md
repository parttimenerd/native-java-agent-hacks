# heap-dumper-seam-probe

JVMTI agent that proves the real `VM_HeapDumper::doit()` VM operation is a
patchable seam in the `jcmd GC.heap_dump` path.

## Technique

- Add a sanctioned shared-vtable descriptor for `VM_HeapDumper::doit()` in
  `hotpatch/slot_descriptors.h`
- Patch that slot with `hp::VtablePatch`
- Log a before/after marker and forward to the original implementation
- Expose the invocation count back to Java via `RegisterNatives`

This is a forwarding probe only: it does not suppress or rewrite the dump.

## Demo

The demo self-invokes:

```sh
jcmd <pid> GC.heap_dump /tmp/heap-dumper-seam-probe.hprof
```

and asserts that:

- `VM_HeapDumper::doit()` was observed exactly once
- the requested heap dump file exists
- the file is non-empty

## Why this exists

Existing heap-dump experiments in this repo patch the operator-facing
`HeapDumpDCmd::execute` surface. This probe validates a lower seam inside the
actual heap-dump VM operation before attempting dumper-level sanitization.

## Building and testing

```sh
make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/experiments/heap-dumper-seam-probe clean all check
```

Expected output includes:

```text
HEAP-DUMPER-SEAM-PROBE calls=1 exists=true size=12345
DEMO-PASS
```

## Verified on

- SapMachine 25, aarch64 macOS Sequoia

## Limitations

- Covers the `jcmd GC.heap_dump` path exercised by the demo; other dump entry
  points are not yet characterized
- Observe-only: the real dump still runs and writes the requested HPROF
- This validates the seam only; it is not yet a sanitizer