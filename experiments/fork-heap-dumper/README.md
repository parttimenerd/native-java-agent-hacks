# fork-heap-dumper

Heap dumps written by a `fork()`ed copy of the JVM. The application pauses
only for the `fork()` — tens of milliseconds with transparent huge pages —
instead of for the whole dump. The price is memory: up to one extra copy of
the heap while the dump is written.

Nothing changes in how you take a dump: `jcmd GC.heap_dump`, `jmap -dump`,
`HotSpotDiagnosticMXBean.dumpHeap` and `-XX:+HeapDumpOnOutOfMemoryError` all
go through the fork once the agent is loaded.

```sh
java -agentpath:$PWD/build/libfork_heap_dumper.so -XX:+UseTransparentHugePages -jar app.jar
jcmd <pid> GC.heap_dump /tmp/app.hprof        # returns after the fork
# /tmp/app.hprof.part while the child writes, renamed to /tmp/app.hprof when complete
jcmd <pid> GC.heap_dump -gz=1 /tmp/app.hprof.gz
```

The application's stderr gets one line per dump:

```
[hotpatch] fork-heap-dumper: forked child 2633331 for /tmp/app.hprof (fork_ms=43.93)
[hotpatch] fork-heap-dumper: complete path=/tmp/app.hprof bytes=1344669455 fork_ms=43.93 dump_ms=3423.8 child_pid=2633331 extra_mem_mb=2201 (private_mb=2182 page_tables_mb=19)
```

## How it works

Every heap dump runs as the VM operation `VM_HeapDumper` at a safepoint,
where all Java threads are stopped. The agent patches its `doit()` vtable
slot:

```
jcmd / jmap / MXBean / OOME
  └─ HeapDumper::dump: opens <path>, runs VM_HeapDumper at a safepoint
       └─ VM_HeapDumper::doit  (patched; VM thread, all Java threads stopped)
            find the dump file, rename it to <path>.part
            fork()
            ├─ parent: point its fd at /dev/null, return without dumping
            │          → safepoint ends, the application continues
            │          → HotSpot "finishes" an empty dump (9-byte end record to /dev/null)
            │          → jcmd prints "Heap dump file created [9 bytes ...]"
            └─ child:  a copy-on-write snapshot frozen at the safepoint
                       original doit(): header, classes, threads, heap
                       append <path>.p0 + HEAP_DUMP_END (what DumpMerger does)
                       rename <path>.part → <path>, _exit()
```

- **Why at the safepoint:** at a safepoint the heap, thread stacks and
  metadata are consistent. `fork()` copies only the calling thread, so the
  child holds that consistent state with no other thread able to change it.
- **The child has no GC worker threads.** Before dumping, it patches its own
  copy of the heap object's vtable: `safepoint_workers()` returns none (the
  dump runs single-threaded) and `collect_as_vm_thread()` does nothing (no GC
  before the dump). The parent's vtable is untouched — after `fork()` the
  child's memory is private.
- **Finding the file:** HeapDumper opens the output file before the VM
  operation, so at the safepoint it is an empty, write-only regular file. If
  the application holds other such files (neo4j does), the newest one wins,
  if it is unique and less than a minute old. Otherwise the dump runs
  normally, in-process.
- **The parent's own dump goes to `/dev/null`:** HotSpot merges segment files
  and writes the end record after `doit()` returns, on the thread that asked
  for the dump. That thread does not exist in the child, so the child does
  both itself, and the parent's copy of the file descriptor is redirected so
  it cannot write into the child's file.
- The child `_exit()`s without any JVM shutdown; a reaper thread in the
  parent waits for it, logs the result, and kills it after `timeout=` seconds.

## Benchmarks

[Renaissance](https://renaissance.dev) 0.16.2 benchmarks, each dumped once
while running (after 60 s warm-up). Linux x86_64, Temurin 25.0.5, G1,
`-Xms8g -Xmx8g`, dumps to an SSD. Scripts: [bench/](bench/).

**Application pause** (the `HeapDumper` safepoint from `-Xlog:safepoint`):

| workload | allocation | normal, parallel | normal, single-threaded | fork | fork + THP |
|---|---|---|---|---|---|
| page-rank | 1.3 GB/s | 428 ms | 5,750 ms | 291 ms | **32 ms** |
| finagle-chirper | 4.7 GB/s | 688 ms | 20,060 ms | 363 ms | **60 ms** |
| akka-uct | 12 GB/s | 160 ms | 9,247 ms | 251 ms | **36 ms** |
| neo4j-analytics | 1.7 GB/s | 96 ms | 963 ms | 344 ms | **45 ms** |

"normal" is `jcmd GC.heap_dump -all` without the agent (parallel is the
default; single-threaded is `-parallel=1`). "THP" is
`-XX:+UseTransparentHugePages`.

**Extra memory and dump time** of the fork dump:

| workload | resident before | extra memory | extra + THP | dump time | dump time + THP |
|---|---|---|---|---|---|
| page-rank | 6.8 GB | 6.1 GB | 5.5 GB | 13 s | 6 s |
| finagle-chirper | 8.5 GB | 8.2 GB | 7.8 GB | 94 s | 18 s |
| akka-uct | 5.7 GB | 5.4 GB | 5.4 GB | 21 s | 26 s |
| neo4j-analytics | 8.5 GB | 2.2 GB | 2.2 GB | 6 s | 3.4 s |

Dump time is from the fork until the file is complete; the application runs
during all of it. Fork dumps contain unreachable objects too (no GC before
the dump), so their files vary in size with how much garbage the heap holds
at that moment.

### Reading the numbers

**The pause is the `fork()`.** `fork()` copies the page tables: 250–360 ms
for these 6–9 GB processes with 4 KB pages. With transparent huge pages the
heap is mapped in 2 MB pages and the fork takes 27–52 ms — 3–13× shorter
than the parallel in-process dump, 20–300× shorter than the single-threaded
one. Without THP the fork is not reliably faster than G1's parallel dump.

**The extra memory is close to the whole heap for busy applications.** After
`fork()` every page is shared. The first write to a page copies it; the
original then belongs to the child alone. page-rank allocated ~16 GB during
its 13 s dump — twice its 8 GB heap — so 6.1 GB of its 6.8 GB was copied.

Where the writes come from (G1):

1. **Eden reuse:** new objects go into eden regions that were already used
   before the fork, so every allocation writes to a shared page. With 16 GB
   allocated, every eden region gets reused several times.
2. **Young GCs:** each one copies live objects into survivor and old regions,
   writing to those pages too.
3. **GC bookkeeping:** forwarding pointers, card table, remembered sets, mark
   bitmaps and mixed GCs touch old regions as well. So even old data that
   never changed still gets its pages written.

Rule of thumb: **extra memory ≈ min(resident heap, memory written during the
dump)**. Applications allocating more than about heap size ÷ dump time
(8 GB ÷ 13 s ≈ 0.6 GB/s here) should budget for a full second copy of the
heap while a dump is written. THP barely changes this: Linux copies only the
written 4 KB even inside a huge page; THP runs are slightly lower only
because their dumps finished sooner.

### How the extra memory is measured

After `fork()` every page is shared; a page becomes private to the child as
soon as either process writes it (the writer gets the copy). So the child's
private memory (`Private_Clean` + `Private_Dirty` in
`/proc/self/smaps_rollup`) plus its page tables (`VmPTE`) is exactly the RAM
the dump costs on top of the application. Both only grow while the child
runs; the child measures itself just before `_exit()` and reports through a
pipe (the parent also samples 4×/s as a fallback). The page cache used for
writing the file is not counted (it is reclaimable).

Calibration: an application that rewrites exactly N MB of its heap while the
child dumps, and allocates nothing else:

| rewritten | measured `extra_mem_mb` |
|---|---|
| 0 MB | 8 (3 MB child + 5 MB page tables) |
| 200 MB | 208 |
| 500 MB | 508 |

macOS has no per-process equivalent, so no memory figure is reported there.

## Limitations

- **Memory:** see above — up to one extra copy of the resident heap for the
  duration of the dump. Under memory pressure the OOM killer may pick the
  child (or the application).
- **Unreachable objects are included**, also for `jcmd GC.heap_dump` without
  `-all` and for `dumpHeap(path, live=true)`: the child cannot run a GC.
- **Single-threaded:** the child writes (and compresses, with `-gz`) on one
  thread, so dumps take longer — but the application is not paused.
- **jcmd returns before the file is complete.** It reports
  `Heap dump file created [9 bytes …]`; the file appears under its name when
  the child has finished (`<path>.part` until then). The JFR `jdk.HeapDump`
  event also shows the 9-byte parent dump.
- **Locks held by other threads at the fork stay held in the child.** Java
  threads are stopped at the safepoint, but compiler, GC and JFR threads are
  not; if the dump needs a lock one of them held, the child hangs and is
  killed after `timeout=` (default 600 s). The application is unaffected; the
  dump fails (`FAILED` in the log, `.part` removed).
- A crash in the child writes `hs_err_pid<child>.log` and kills only the
  child. On Linux the child dies with the application (`PR_SET_PDEATHSIG`);
  a normal JVM exit therefore waits (up to `timeout=`) for in-flight dumps.
- If the dump file cannot be identified (several new empty write-only files)
  or `fork()` fails, the dump runs normally, in-process.

## Options

`-agentpath:libfork_heap_dumper.so=timeout=600`

| option | default | meaning |
|---|---|---|
| `timeout` | 600 | seconds before a hanging child is killed |

## Test

`make check` runs `Demo.java` with the agent: an MXBean dump (`live=true`),
`jcmd GC.heap_dump -gz=1 -parallel=4`, `jcmd GC.heap_dump -all` and
`jmap -dump`, while a mutator thread records its longest stall. Each file
must appear complete (HPROF header, `HEAP_DUMP_END`, a marker string, no
`.part`/`.p0` left over); `verify_hprof.py` from heap-dumper-sanitizer then
parses one in full. `tests/agents/test_fork_heap_dumper.py` asserts the same
from pytest.

Benchmarks: `bench/renaissance.sh <renaissance-gpl-0.16.2.jar> <dump dir>`
(Linux; `bench/bench.sh` runs any other workload the same way).

**Verified on:** SapMachine 25, 26 and 27 aarch64 macOS; Temurin 25 x86_64 Linux.
