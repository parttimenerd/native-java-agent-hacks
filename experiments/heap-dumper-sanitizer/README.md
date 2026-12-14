# heap-dumper-sanitizer

A JVMTI agent that makes every heap dump of the JVM it runs in **free of
primitive-array contents**: while HotSpot writes the dump, the agent zeroes
the element bytes of every `byte[]`, `char[]`, `short[]`, `int[]`, `long[]`,
`float[]`, `double[]` and `boolean[]` in the dump writer's output buffer —
before the bytes reach the file or the gzip compressor. Since `String`s are
backed by `byte[]`, string contents are gone too.

The result is a normal, structurally valid HPROF file that opens in Eclipse
MAT, VisualVM, `jhat` and
[hprof-analyzer](https://github.com/parttimenerd/hprof-analyzer): same
objects, same classes, same references, same array lengths — just no array
data. Neither the live heap nor the written file is ever modified after the
fact; sanitization happens on the fly.

It covers every way HotSpot dumps a heap: `jcmd GC.heap_dump` (plain, `-gz=N`,
`-parallel=N`, `-all`), `HotSpotDiagnosticMXBean.dumpHeap()`, `jmap -dump`,
and `-XX:+HeapDumpOnOutOfMemoryError`.

> Research code: it patches HotSpot internals (vtable slots of `DumpWriter`,
> `VM_HeapDumper`, `HeapDumpDCmd`, `FileWriter`, and the JMM function table).
> Use it where an unredacted dump would be worse than no dump, and check the
> result with the bundled verifier.

## What is redacted — and what is not

| HPROF content                                          | In the dump        |
|--------------------------------------------------------|--------------------|
| Primitive array elements (`byte[]`, `char[]`, `int[]`, `long[]`, …) | **zeroed** |
| `String` contents (`String.value` is a `byte[]`)       | **zeroed**         |
| Primitive array lengths                                | kept               |
| Instance fields of primitive type (`int pin`, `long token`, `double balance`) | **kept** |
| Static fields of primitive type, constant-pool values  | **kept**           |
| Object references, object arrays (`Object[]`, `String[]` element ids) | kept |
| Class, field and method names (HPROF UTF8 records), thread stacks | kept    |

So a password held in a `String`, `char[]` or `byte[]` disappears, but a PIN
stored in an `int` field does not. If you need scalar fields gone as well,
post-process the dump with `hprof-redact --complete` (hprof-analyzer).

Plain dumps additionally get a 23-byte `0xDE "HPROF-REDACT"` marker record
in front of `HEAP_DUMP_END` (also inside gzip dumps), which hprof-analyzer ≥
0.3.0 reports as "redacted"; other tools skip it by its length. Disable with
`skip_marker`.

## Quick start

```sh
# 1. Build (needs clang++, a JDK 25+ with $JAVA_HOME/include, make)
make -C experiments/heap-dumper-sanitizer all
AGENT=$PWD/experiments/heap-dumper-sanitizer/build/libheap_dumper_sanitizer.dylib   # macOS
AGENT=$PWD/experiments/heap-dumper-sanitizer/build/libheap_dumper_sanitizer.so      # Linux

# 2. Start your application with the agent
java -agentpath:$AGENT -jar app.jar

# 3. Dump as usual — every one of these is sanitized
jcmd <pid> GC.heap_dump /tmp/app.hprof
jcmd <pid> GC.heap_dump -gz=1 /tmp/app.hprof.gz
jmap -dump:format=b,file=/tmp/app.hprof <pid>
#   …or HotSpotDiagnosticMXBean.dumpHeap(), or -XX:+HeapDumpOnOutOfMemoryError

# 4. Verify (reads plain and gzip dumps; exit 0 = sanitized)
python3 experiments/heap-dumper-sanitizer/verify_hprof.py /tmp/app.hprof --secret 'my-password'
```

The agent path must be absolute. With `-agentpath:` the agent is active from
JVM start, so no dump can slip through. It can also be attached to a running
JVM (see [Attaching later](#attaching-to-a-running-jvm)).

## Walkthrough

`SecretApp.java` (built into `build/` by `make all`) holds a password
`String`, a PIN as `char[]`, a key as `byte[]`, account numbers as `long[]`
and an object with scalar fields, then waits:

```sh
cd experiments/heap-dumper-sanitizer
java -agentpath:$PWD/build/libheap_dumper_sanitizer.dylib -cp build SecretApp wait &
# SECRETS password=S3CR3T-2SCECNR-PASSWORD owner=owner-358df-alice pin=PIN9234 key=a5b8… account=dec0ded5ec2e701
# READY 41234

jcmd 41234 GC.heap_dump /tmp/secret-app.hprof
```

The application's stderr shows what happened:

```
[hotpatch] heap-dumper-sanitizer: patched VM_HeapDumper::doit — HPROF prim-array stream sanitizer active
[hotpatch] heap-dumper-sanitizer: dumping to /tmp/secret-app.hprof
[hotpatch] heap-dumper-sanitizer: injected 0xDE redact marker before HEAP_DUMP_END
[hotpatch] heap-dumper-sanitizer: zeroed 9231 prim arrays, 262488 bytes
[hotpatch] heap-dumper-sanitizer: session complete, writers=1 degradedFlushes=0
```

Check the file:

```
$ python3 verify_hprof.py /tmp/secret-app.hprof --secret S3CR3T-2SCECNR-PASSWORD
file:            /tmp/secret-app.hprof (plain, 4101804 bytes HPROF)
structure:       47969 records, HEAP_DUMP_END at EOF: True
prim arrays:     10506 (281632 element bytes)
non-zero arrays: 0
redact marker:   True
secret 'S3CR3T-2SCECNR-PASSWORD': absent
SANITIZED
```

The same app dumped without the agent:

```
non-zero arrays: 9231 {'byte': 8778, 'char': 6, 'int': 444, 'short': 1, 'long': 2}
redact marker:   False
secret 'S3CR3T-2SCECNR-PASSWORD': FOUND
NOT SANITIZED
```

`SecretApp mxbean <file.hprof>` dumps itself through the MXBean, and
`java -Xmx48m -XX:+HeapDumpOnOutOfMemoryError -XX:HeapDumpPath=/tmp/oom.hprof
-agentpath:… -cp build SecretApp oom` runs out of memory on purpose.

`verify_hprof.py` walks every record independently of the agent, fails
(exit 2) if the file is not complete HPROF, and fails (exit 1) if any
primitive array still holds a non-zero byte or a `--secret` string occurs
anywhere in the file (Latin-1, UTF-8 and UTF-16 are searched). `--json`
prints the report as JSON.

## Options

Comma-separated after the agent path: `-agentpath:/path/libheap_dumper_sanitizer.dylib=skip_marker,quiet`

| Option        | Default | Meaning |
|---------------|---------|---------|
| `skip_marker` | off     | Do not add the `0xDE HPROF-REDACT` marker record |
| `verbose`     | off     | Debug logging (per-writer buffer layout, …) |
| `trace`       | off     | Even more logging |
| `quiet`       | off     | Errors only |

Default logging prints one line per dump plus errors, all prefixed
`[hotpatch] heap-dumper-sanitizer:` on the JVM's stderr. An unknown option
aborts JVM startup with
`unknown option 'x' (valid, comma-separated: skip_marker, verbose, quiet, trace)`
— a typo never silently runs the JVM unprotected. (`no_verify_sweep` from
older versions no longer exists: the agent never re-opens the written file.)

## Attaching to a running JVM

```sh
jcmd <pid> JVMTI.agent_load /abs/path/libheap_dumper_sanitizer.dylib            # default options
jcmd <pid> JVMTI.agent_load /abs/path/libheap_dumper_sanitizer.dylib quiet,skip_marker
```

Dumps taken after the attach are sanitized (`… sanitizer active (attached)`
appears on the JVM's stderr). Dumps taken *before* are not, which is why
`-agentpath` at startup is the recommended setup. JDK 21+ prints a warning
for dynamically loaded agents unless the JVM runs with
`-XX:+EnableDynamicAgentLoading`.

## Troubleshooting

The agent fails closed: when it cannot guarantee a sanitized dump it refuses
the dump or zeroes the data, it never writes an unsanitized one.

| You see | Meaning | What to do |
|---|---|---|
| `jcmd … GC.heap_dump` prints nothing and no file appears; the JVM logs `refusing heap dump because DumpWriter::flush could not be sanitized (…)` | The agent could not install its flush hook (unsupported JVM build, or the memory protection could not be changed), so it refused before the file was created | Check the JVM version against *Verified on*; look for earlier `[hotpatch] ERR` lines |
| `HotSpotDiagnosticMXBean.dumpHeap` throws `IOException: heap-dumper-sanitizer refused heap dump because …` | Same refusal, reported to the Java caller | as above |
| `refusing heap dump because another heap dump session is already active` | Two dumps were requested at the same time; the agent sanitizes one at a time | Retry when the first dump has finished |
| `cannot track a DumpWriter stream — zeroing its whole buffer` and `degradedFlushes=N` (N > 0) | The agent could not locate the output buffer of one of HotSpot's dump writers, so it zeroed everything that writer produced | The dump is **unusable** (but leaks nothing); please report the JVM version |
| JVM does not start: `patch failed (…) — rolling back; heap dumps are NOT sanitized` | A required HotSpot symbol/vtable slot was not found on this JVM | Unsupported JVM build |
| JVM does not start: `unknown option '…'` | Typo in the options | Use one of the listed options |
| `verify_hprof.py` says `NOT-HPROF` | The file is truncated or not HPROF (e.g. the dump failed with ENOSPC) | Check disk space and the JVM's stderr |

## How it works

```
jcmd GC.heap_dump ─► HeapDumpDCmd::execute       vtable patch   ┐
MXBean.dumpHeap   ─► JMM DumpHeap0 table slot    pointer patch  ├─ begin a dump session:
jmap / OOME / …   ─► VM_HeapDumper::doit          vtable patch   ┘  arm the DumpWriter::flush patch
                                                                     (or refuse the dump)
every DumpWriter::flush()   ← vtable patch, only while a session runs
  main writer + one writer per parallel dump worker, each its own HPROF stream
  └─ per-writer HPROF state machine (hprof_scanner.h) walks the buffer and
     zeroes PRIM_ARRAY_DUMP element bytes in place, then the original flush
     writes them (to the file, or into the gzip compressor)

main writer flushes HEAP_DUMP_END  → insert the 0xDE marker in front of it,
                                     end the session
~FileWriter of the dump file        → end a session whose dump failed mid-write
```

* **Why `DumpWriter::flush`.** Every byte HotSpot writes — including the
  bytes `VM_HeapDumper` writes inline via `write_fast()` — passes through the
  writer's buffer and `flush()`, *before* gzip compression. `FileWriter`
  would only see compressed bytes in `-gz` mode.
* **Stream tracking.** HPROF records are split across 1 MiB flushes at
  arbitrary byte offsets, so each `DumpWriter` gets its own resumable parser
  (`hprof_scanner.h`, unit-tested standalone in `hprof_scanner_test.cpp` by
  cutting a synthetic stream at every possible slice size). The main writer's
  stream starts with the `JAVA PROFILE 1.0.2` header, parallel worker streams
  directly with a `HEAP_DUMP_SEGMENT`. A sub-record tag the parser does not
  know makes the rest of its segment unparseable — that remainder is zeroed.
* **Buffer layout discovery.** `DumpWriter` is not in `gHotSpotVMStructs`, so
  its `_buffer / _size / _pos` offsets are discovered on each writer's first
  flush: the first `(pointer, size, pos)` field triple whose pointer is a
  readable buffer of exactly `size` bytes and whose `[0, pos)` bytes parse as
  strict HPROF. After the original flush, `_pos` must have been reset to 0.
  Any doubt → that writer is zeroed wholesale (see Troubleshooting).
* **Parallel dumps** (`-parallel=N`, also the default for large heaps): up to
  128 writers are tracked at once; `DumpMerger` re-feeds the already
  sanitized segments through the main writer, which is harmless.
* **One session at a time.** The flush hook and writer table are shared, so a
  dump requested while another one runs is refused (the dump is retried by
  the operator, never written unsanitized).
* **`-gz=N`.** Sanitization happens before compression; while `DumpMerger`
  copies the workers' gzip members through the main writer, parsing pauses.
* All patches are reverted at `VMDeath` and in `Agent_OnUnload`.

| Patched                                  | How                   | Why |
|------------------------------------------|-----------------------|-----|
| `HeapDumpDCmd::execute` (vtable slot)    | `hp::VtablePatch`     | session around `jcmd GC.heap_dump`; refuse before the file is created |
| JMM `DumpHeap0` (function-table entry 30)| pointer swap          | session around `HotSpotDiagnosticMXBean.dumpHeap` |
| `VM_HeapDumper::doit` (vtable slot 0)    | `hp::VtablePatch`     | session for jmap / OOME / other dump paths |
| `DumpWriter::flush` (vtable slot 3)      | `hp::VtablePatch`     | the sanitizer itself, installed per session |
| `FileWriter` destructors (D0/D1)         | `hp::VtablePatch`     | end sessions of dumps that fail mid-write |

## Performance

Zeroing is a `memcmp`/`memset` over buffers HotSpot is about to write anyway;
on SapMachine 25 aarch64 a 4 MB dump took ~69 ms with the agent vs ~75 ms
without (noise), `-gz=1` ~91 vs ~90 ms.

## Building and testing

```sh
make -C experiments/heap-dumper-sanitizer all        # agent, unit test, SecretApp, Demo
make -C experiments/heap-dumper-sanitizer unit-test  # HPROF parser unit test (no JVM)
make -C experiments/heap-dumper-sanitizer check      # unit test + Demo scenario suite
python3 -m pytest tests/agents/test_heap_dumper_sanitizer.py -v
```

`make test` runs `Demo.java`, which exercises plain, gz, MXBean, parallel and
overlapping (concurrent jcmd / MXBean) dumps in one JVM and twice more with
the flush hook forced to fail (`HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH=1`,
a test-only switch) to check the fail-closed refusals.
`HEAP_DUMPER_SANITIZER_TEST_FORCE_UNKNOWN_LAYOUT=1|2` (test-only, read once at
load) makes DumpWriter buffer discovery fail for every writer (1) or every
writer after the first (2). A writer with an unknown layout is zeroed using
the layout of another writer; if none is known, the dump's files are truncated
when closed, so no usable primitive-array bytes are left behind. (In that last
case the unsanitized bytes do sit in the file until it is closed and truncated;
it only happens when no writer of the dump could be analysed at all.) Demo writes its dumps
(one is ~300 MB) to a temporary directory that is removed on exit.

The pytest suite follows the workflows above with `SecretApp` and parses
every produced file with `verify_hprof.py`: jcmd plain / `-gz=1` /
`-parallel=4` / `-all`, repeated parallel dumps, MXBean, OOME, `jmap`,
dynamic attach, `skip_marker`, NMT and `-XX:-UseCompressedOops`, the
fail-closed paths, a control run without the agent (the secrets *are* found),
and that a pre-existing file at the dump path is never modified.

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
OpenJDK 26 · aarch64 · macOS (local test runs)

## Limitations

* Only primitive-array elements are redacted (see the table above).
* Dumps taken before a dynamic attach are not sanitized.
* Only one dump at a time; concurrent requests are refused, not queued.
* If no DumpWriter of a dump can be analysed, the dump is truncated to an empty
  file on close (the bytes exist on disk until then). After such a dump that
  was not started via `jcmd` or the MXBean (jmap, OOM), further dumps are
  refused until the JVM restarts.
* The `jcmd` refusal is only visible in the target JVM's log: `jcmd` itself
  prints nothing for a refused `GC.heap_dump`.
* Relies on HotSpot internals (`DumpWriter`'s field order, vtable slots, the
  JMM table index) that are discovered or verified at load time but could
  change in future JDKs; on an unknown layout the agent refuses or zeroes
  rather than leaks.
