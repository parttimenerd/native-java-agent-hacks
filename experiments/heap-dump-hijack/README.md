# heap-dump-hijack

JVMTI agent that intercepts all heap dump requests and writes a fake but
syntactically valid HPROF header in place of the real dump.

## Technique

Patches vtable slot 2 of `HeapDumpDCmd::execute(DCmdSource, JavaThread*)` —
the shared dispatch slot for every heap dump request regardless of origin
(jcmd, JMX, VisualVM, JConsole). The replacement writes a minimal HPROF file
(`JAVA PROFILE 1.0.2` magic, id_size, timestamp) to `/tmp/fake_heap.hprof`
and returns without calling the original.

## Demo

```sh
make test
```

Runs `jcmd <pid> GC.heap_dump /tmp/real.hprof` against the live JVM. The
agent intercepts the request; `/tmp/fake_heap.hprof` is created with the fake
header while `/tmp/real.hprof` is never written.

## Notes

- Covers all requestor surfaces uniformly — any path that goes through the
  DCmd is intercepted.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
