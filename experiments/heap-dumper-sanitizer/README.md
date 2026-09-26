# heap-dumper-sanitizer

JVMTI agent that preflights both `jcmd GC.heap_dump` and
`HotSpotDiagnosticMXBean.dumpHeap()`, intercepts the HPROF byte stream, and
zeros every primitive array element before the data reaches disk (or the
compressor) — without modifying the live Java heap and without patching
assembly instructions.

Works for both plain and `-gz=1` compressed heap dumps.

The resulting dump is a valid HPROF file that opens cleanly in Eclipse MAT,
[hprof-analyzer](https://github.com/parttimenerd/hprof-analyzer), and `jhat`.
The object graph, class metadata, instance scalar fields, and string content are
all preserved; only primitive array element bytes are zeroed.

This is intentionally a research/educational probe into HotSpot internals and
is not a production redaction tool.

## What it does

- Intercepts `HeapDumpDCmd::execute()` first so operator-triggered dumps are
  refused before any output file is created unless sanitization is ready.
- Patches the management extension's `DumpHeap0` JMM function-pointer slot so
  `HotSpotDiagnosticMXBean.dumpHeap()` is also refused before file creation if
  sanitization cannot be guaranteed.
- Intercepts `VM_HeapDumper::doit()` (the VM safepoint operation that drives
  the entire heap dump) as a backstop for non-`jcmd` entry paths.
- Patches the `FileWriter` destructor vtable slots (D0/D1 of `__ZTV10FileWriter`)
  as the session finalize of last resort: a dump that dies mid-write (ENOSPC)
  never emits the end record, and the destruction of the main writer is the
  only lifecycle point that runs on every success and error path (see
  "Session completion trigger").
- Patches `DumpWriter::flush` (slot 3 of `__ZTV10DumpWriter`) globally while
  the dump runs.  Every byte that any `DumpWriter` instance flushes to its
  output (whether to a plain `FileWriter` or through `GZipCompressor`) passes
  through the replacement function first.
- Enforces a single active heap-dump session at a time inside the target JVM so
  mixed entry paths cannot race the shared `DumpWriter::flush` hook.
- Runs a per-`DumpWriter` HPROF stream state machine that tracks the current
  position in the HPROF byte stream and zeroes the element-data bytes of every
  `PRIM_ARRAY_DUMP` (tag `0x23`) sub-record before forwarding the buffer to
  the real `flush`.

No heap bytes are touched.  Zeroing happens in the `DumpWriter`'s output
buffer, not in the live object graph.

## Technique

```
jcmd GC.heap_dump
  └─► HeapDumpDCmd::execute()  ← VtablePatch (slot 2) — fail-closed preflight
      │
      │  (if DumpWriter::flush patch installs cleanly)
      ▼
    VM_HeapDumper::doit()    ← VtablePatch (slot 0) — backstop hook
      │
      │  (for the duration of the dump)
      ▼
    DumpWriter::flush()      ← VtablePatch (slot 3) — byte-stream hook
            │
            ▼
        HPROF state machine — per-DumpWriter, byte-exact parser
            │  element bytes zeroed in-buffer
            ▼
        ┌─────────────────────────────────────────┐
        │ plain mode          │ -gz=1 mode        │
        │ FileWriter::write   │ GZipCompressor     │
        │ → OS file           │ → FileWriter → OS │
        └─────────────────────────────────────────┘
            │
            │  flush hook sees the HPROF_HEAP_DUMP_END (0x2C) record leave
            │  the main writer (i.e. after the final DumpMerger flush)
            ▼
        verification sweep, then 0xDE HPROF-REDACT marker splice
        at byte 31 (right after the HPROF file header; plain dumps only)

    HotSpotDiagnosticMXBean.dumpHeap()
      └─► libmanagement_ext: jmm_interface_management_ext->DumpHeap0
          ← patched JMM function-pointer slot — fail-closed preflight
          │
          ▼
        HeapDumper::dump(...)
          │
          ▼
        VM_HeapDumper::doit() / DumpWriter::flush()  ← same sanitizer path
```

### Why `DumpWriter::flush` rather than `FileWriter::write_buf`

`FileWriter::write_buf` receives gzip-compressed bytes when `-gz=1` is active,
making HPROF parsing impossible.  `DumpWriter::flush` is called before
compression; it always holds the raw, uncompressed HPROF byte stream in
`_buf[0.._pos]`.

### Why `DumpWriter::flush` rather than `AbstractDumpWriter::write_raw`

`VM_HeapDumper::work()` inlines many small writes (record headers, type bytes,
counts) directly into the `DumpWriter` buffer via the `write_fast()` path,
bypassing `write_raw`'s virtual dispatch.  `flush()` sees every byte from
every path.

### DumpWriter object layout

From SapMachine 25 aarch64 disassembly:

| Offset | Field        | Purpose                                    |
|--------|--------------|--------------------------------------------|
| +0x08  | `_buf`       | buffer base pointer                        |
| +0x18  | `_pos`       | bytes currently in buffer (flush length)   |
| +0x30  | `_compressor`| non-null iff `-gz` is active               |

The replacement reads `_buf` and `_pos` directly to find the raw bytes to scan.

### Fail-closed behavior

If the `DumpWriter::flush` patch cannot be installed, the agent refuses the
heap dump rather than allowing the JVM to write an unsanitized HPROF.

- For `jcmd GC.heap_dump`, the refusal happens in `HeapDumpDCmd::execute()` so
  the requested output path is never created.
- For `HotSpotDiagnosticMXBean.dumpHeap()`, the refusal happens in the
  management extension's `DumpHeap0` dispatch slot before the JVM opens the
  output file.

OpenJDK details behind this split:

- `GC.heap_dump` is a diagnostic command handled by `HeapDumpDCmd::execute()`.
- `HotSpotDiagnosticMXBean.dumpHeap()` bypasses that dcmd path and calls the
  JMM entry `jmm_DumpHeap0`, which then calls `HeapDumper::dump(...)`
  directly.

### Parallel dumper

`jcmd GC.heap_dump -parallel=N` (JDK 19+) is the true multi-worker path:
`VM_HeapDumper` partitions the heap across N dump workers, each with its own
`DumpWriter` writing a private `.p<i>` segment file concurrently, plus the
metadata `DumpWriter` writing the file header into the final output.  After
the dump, `DumpMerger` concatenates the per-worker files into the final
HPROF.  Sanitization happens in-process per buffer flush, so merged output is
always fully sanitized.

This agent maintains a separate `HprofState` per `DumpWriter` pointer, under
a single mutex, in a pre-allocated table of 128 slots (metadata writer +
workers).  With `-parallel=4` on a ~300 MB heap, 5 distinct writers are
observed (1 metadata + 4 workers) with `degradedFlushes=0`; each session logs
`... session complete, writers=N degradedFlushes=M`.

If more than 128 distinct `DumpWriter` addresses appear in one session, the
agent **fails closed**: it cannot track the stream position of an unknown
writer, and an untracked parser could leak prim-array bytes, so the whole
flush buffer is zeroed and `degradedFlushes` is incremented.  The resulting
dump is structurally unusable, which is the point — garbage is detected
downstream, a silent leak is not.

The metadata `DumpWriter` stream starts with the HPROF file header magic
(`JAVA PROFILE 1.0.2\0`, first byte `0x4a` = `'J'`).  Worker `DumpWriter`
streams start directly with a `HEAP_DUMP_SEGMENT` record (first byte `0x1c`),
with no file header.  The state machine is initialised to `FILE_HDR` for the
metadata stream and directly to `TOP_TAG` for worker streams, based on the
first byte observed.

### Runtime struct layout discovery

`DumpWriter`/`fileWriter` are **not** exported in `gHotSpotVMStructs`
(checked against `src/hotspot/share/runtime/vmStructs.cpp`), and no field
offset is hard-coded either.  On the first intercepted flush (mutex-held, so
parallel workers cannot race it) the agent resolves the layout from live
values:

| field     | how it is found |
|-----------|-----------------|
| `_buffer` | the object's large malloc-backed pointer field(s); gz-mode `DumpWriter`s carry up to three (`_buffer`, `_out_buffer`, `_tmp_buffer`) |
| `_pos`    | size_t field whose value fits the buffer capacity |
| dump path | pointer field whose target's +8 slot is an existing, printable, bounded C string |

When several (buffer, pos) pairs are plausible (gz mode), the same HPROF
scanner disambiguates by **content**: it dry-runs in strict mode (file-header
magic, top-level tag whitelist, valid prim-array element types) over each
candidate pairing of the flush payload — zlib staging bytes never survive
that.  When the `_pos`/`_size` twins are indistinguishable by value (full
buffer flush), the remaining candidates are tried in turn and each pick is
verified empirically: the real `_pos` is reset to 0 by the original
`flush()`.  An inconsistency that survives all candidates flips the layout
into the BOGUS state, and **all buffers are zeroed** on every later flush
(fail closed — the dump is destroyed but nothing leaks).

### Session completion trigger

A heap dump file is *not* finished when `VM_HeapDumper::doit()` returns:
`HeapDumper::dump()` runs `DumpMerger::do_merge()` afterwards on the caller's
thread, appending every `<file>.pN` chunk and finally the 9-byte
`HPROF_HEAP_DUMP_END` (0x2C) record.  Wrapping only `doit` and touching the
file at that point splices the marker into a half-written file (an earlier
revision silently corrupted every jmap/OOM dump that way).

So the flush hook watches the *main* writer (the one whose stream began with
the file header): when the 0x2C record drains out of it — equivalently, when a
flush carries exactly the 9-byte end record — the file is complete, and the
session completes right after the original `flush()` returns: patch revert,
verification sweep, marker splice, claim release.  Entry wrappers that already
enclose the merge (`HeapDumpDCmd::execute`, JMM `DumpHeap0`) defer to the same
trigger; their post-call step is only an abort fallback for dumps that errored
before the end record (writer error, OOM abort).  Doit-only entries (jmap
attach handler, `HeapDumpOnOutOfMemoryError`, `HeapDumpBeforeFullGC`, ...) run
in deferred mode: the flush patch stays installed until the end record
arrives, and the session claim is held so a racing second dump request is
refused cleanly.

The deferred mode has one hard failure case: when a dump dies mid-write
(ENOSPC, I/O error), `DumpMerger::merge_done()` skips the end record
(`merge_error` path), so the flush hook never completes and the claim would be
held forever — poisoning every later dump in that JVM (refused, or worse,
cross-completed by a later dump's own end record, which means sweep + marker
on the dead session's truncated file).  The agent therefore also patches the
**`FileWriter` destructor vtable slots** (D0/D1): every dump's main writer is
destroyed exactly once, on every success and error path.  When the destructor
that owns the captured main-dump path fires with the session still open, the
agent runs the abort finish (no sweep, no marker, in-stream sanitization
counts reported) and releases the claim, so the next dump starts clean.
`FileWriter` identification uses the `_path` field (heapDumperCompression.hpp
layout, fully probe-validated) so parallel-dump segment writers never
finalize the session.  Note: the destructor hook is the *finalize* of last
resort; abort-finished dumps leave a truncated, unmarked file (contents were
still zeroed in-stream up to the failure point).

In gz mode the merge phase *also* copies the per-segment gzip members through
the main writer with the compressor off.  Those byte streams start with
`1F 8B` at a flush boundary (the main writer never splits mid-record), which
the hook detects and freezes parsing for that stream — otherwise the parser
might hallucinate prim arrays inside deflate data and zero compressed output.

### Post-dump verification sweep

Once the file is complete (see above), `verify_and_repair_dump` re-parses it
with the same `HprofState` machine (`FileRepairSink`) and rewrites, via
`pwrite`, any prim-array element run that still contains non-zero bytes.
Expected residual count is **0** — a non-zero repair count is treated as a
bug in the in-stream parser and logged at error level — but the sweep makes
the dump byte-exact even if `-parallel=N` worker splits or a layout mishap
raced the interceptor.  The sweep runs before the `0xDE` marker splice so
offsets are still canonical.

Both the sweep and the marker splice decide **by file content, not by file
name**: the first bytes must read `JAVA PROFILE 1.0.2`.  A gzip stream
(`1F 8B`) — including one written to a name without a `.gz` suffix, since
`jcmd GC.heap_dump -gz=N <any-name>` lets the user pick freely — is skipped
for both; touching a gzip stream would destroy it.

The JVM has closed the file by the time the sweep runs, so the agent opens
the finished dump **exactly once** (`O_RDWR`) and performs sniff + sweep +
splice through that single fd.  Reopening by name per step would be a TOCTOU:
another process could `rename()` a different file over the dump path between
the JVM's close and our reopen; the pinned fd guarantees all three steps
operate on the same inode the JVM wrote.

### HPROF stream layout (abbreviated)

```
[JAVA PROFILE 1.0.2\0][u4 id_size][u8 timestamp]   ← file header (metadata writer only)

[u1 tag][u4 time_us][u4 body_length][body...]        ← top-level record

Inside HEAP_DUMP_SEGMENT (tag 0x1c) or HEAP_DUMP (0x0c) body:
  [u1 sub-tag][...]  per sub-record, including:
    PRIM_ARRAY_DUMP (0x23):
      [u8 id][u4 serial][u4 count][u1 etype]   ← 17-byte header, preserved
      [count × esz bytes]                       ← ZEROED by this agent
```

The state machine handles all sub-record types (`ROOT_*`, `CLASS_DUMP`,
`INSTANCE_DUMP`, `OBJ_ARRAY_DUMP`) precisely enough to stay in sync across
flush boundaries.

## Verification with hprof-analyzer

The sanitized dump was verified with
[hprof-analyzer v0.3.0](https://github.com/parttimenerd/hprof-analyzer/releases/tag/v0.3.0):

```sh
# Download (macOS aarch64)
curl -sL https://github.com/parttimenerd/hprof-analyzer/releases/download/v0.3.0/\
hprof-analyzer-aarch64-apple-darwin.tar.gz | tar xz

# Parse check — should produce a full analysis report with no errors
./hprof-analyzer /tmp/heap-dumper-sanitizer-requested-<pid>-<ts>.hprof
```

The dump parses cleanly.  An independent Python scan of every `PRIM_ARRAY_DUMP`
sub-record in the output confirmed that all 10,273 primitive array records
(across ~328 KB of element data) are fully zeroed, while `INSTANCE_DUMP` scalar
fields, `UTF8` strings, and `OBJ_ARRAY_DUMP` records are untouched.

`hprof-redact`, the `redact` subcommand bundled with hprof-analyzer, performs
the same array-zeroing in a standalone tool.  This agent does it in-process,
transparently to the caller, at the moment of the dump.

## Building and testing

```sh
make -C experiments/heap-dumper-sanitizer all
make -C experiments/heap-dumper-sanitizer test    # DEMO-PASS + GZ-DEMO-PASS on success
```

Expected output includes:

```
HEAP-DUMPER-SANITIZER zeroedArrays=9388 zeroedBytes=328469
    requestedExists=true requestedSize=4254511 replyLooksReal=true
    tokenPresent=false pinPresent=true arraySecretPresent=false
    ownerPresent=true aliasPresent=true markerPresent=true
DEMO-PASS

GZ-HEAP-DUMPER-SANITIZER zeroedArrays=9439 zeroedBytes=8718512
    gzExists=true decompressedSize=12689059 replyLooksReal=true
    gzArraySecretPresent=false gzOwnerPresent=true gzAliasPresent=true
GZ-DEMO-PASS

MXBEAN-HEAP-DUMPER-SANITIZER zeroedArrays=9590 zeroedBytes=21386338
  requestedExists=true requestedSize=25480752
  arraySecretPresent=false ownerPresent=true
MXBEAN-DEMO-PASS

FAIL-CLOSED-SCENARIO jcmdExit=0 requestedExists=false requestedSize=-1
  blockedRequests=1 zeroedArrays=0 zeroedBytes=0 claimedCreated=false
FAIL-CLOSED-PASS

MXBEAN-FAIL-CLOSED-SCENARIO threw=true requestedExists=false requestedSize=-1
  blockedRequests=1 zeroedArrays=0 zeroedBytes=0
  failure=IOException: heap-dumper-sanitizer refused heap dump because
  DumpWriter::flush could not be sanitized
MXBEAN-FAIL-CLOSED-PASS

OVERLAP-SCENARIO successCount=1 failureCount=1 attachRejected=true
  allSuccessesSanitized=true childSanitizedCount=1
  serializedOutcomeOkay=true
OVERLAP-PASS

MIXED-OVERLAP-SCENARIO mxSuccess=true jcmdSuccess=false
  jcmdAttachRejected=false jcmdBlockedWithoutFile=true
  mxSanitized=true jcmdSanitized=true childSanitizedCount=1
  expectedSessions=1 serializedOutcomeOkay=true
MIXED-OVERLAP-PASS

PARALLEL-SCENARIO jcmdExit=0 exists=true size=306001990
  replyLooksReal=true secretPresent=false markerPresent=true
  stringsPresent=true writers=5 degradedFlushes=0
  childZeroedArrays=9203 multiWorker=true
PARALLEL-DEMO-PASS
```

Key flags:
- `arraySecretPresent=false` / `gzArraySecretPresent=false` — the `long[]` and
  `byte[]` secrets are gone in both plain and gz mode
- `markerPresent=true` — the `0xDE HPROF-REDACT\x01\x00` record is present in
  the plain dump, detectable by hprof-analyzer
- `ownerPresent=true`, `aliasPresent=true` — string/object content survives
- `blockedRequests=1` in the forced-failure scenario — the agent refused a heap
  dump when sanitization could not be guaranteed, and no output file was left
  behind
- `MXBEAN-DEMO-PASS` — the direct management API (`HotSpotDiagnosticMXBean`)
  reaches the same sanitized HPROF outcome
- `MXBEAN-FAIL-CLOSED-PASS` — the direct management API also fails closed when
  the flush hook cannot be installed
- `OVERLAP-PASS` — concurrent `jcmd` launches either serialize into sanitized
  dump sessions or lose at the attach layer; no unsanitized winning dump was
  observed
- `MIXED-OVERLAP-PASS` — concurrent `jcmd` + `HotSpotDiagnosticMXBean` requests
  are forced into a single active dump session; the losing `jcmd` may report
  success text without creating a dump file, but no unsanitized file is
  produced and the winning dump remains sanitized
- `PARALLEL-DEMO-PASS` — `GC.heap_dump -parallel=4` runs the real JDK 25
  multi-worker path (metadata writer + dump workers, merged by `DumpMerger`);
  the agent tracked 5 concurrent `DumpWriter` streams, zeroed every prim
  array, and left strings/class names intact
- `tokenPresent=false` — the `long` field token happens to not appear because
  its bit pattern does not occur as a run of bytes in the output (scalar fields
  are preserved but split across smaller output regions in this JVM build)
- `pinPresent=true` — the `int` field pin value (424242) is preserved as
  expected (scalar fields are not sanitized)
- `zeroedArrays=9388` — total `PRIM_ARRAY_DUMP` sub-records zeroed (includes
  all JVM-internal arrays, not just Demo's two arrays)

## Redaction marker

After the dump completes, the agent splices a 23-byte top-level record with
tag `0xDE` into the output file at offset 31 (right after the HPROF file
header).  This matches the format emitted by `hprof-redact`:

```
[0xDE][u4 timestamp=0][u4 length=14]["HPROF-REDACT"][0x01][0x00]
```

`0x01` = lean redaction mode (primitive arrays only).

Tools that understand the marker (hprof-analyzer ≥ 0.3.0) label the dump as
redacted.  Tools that don't (MAT, jhat) skip the record via the standard
length-prefixed skip path and open the file normally.

The marker is injected into plain HPROF files only (decided by sniffing the
file header, not the file name).  For gz-compressed dumps, bytes cannot be
inserted mid-gzip stream, so no marker is written.

## Performance

Measured on SapMachine 25 aarch64, 5-trial average, 4 MB heap dump:

| Mode            | Without agent | With agent | Overhead      |
|-----------------|---------------|------------|---------------|
| Plain dump      | ~75 ms        | ~69 ms     | < noise       |
| `-gz=1` dump    | ~90 ms        | ~91 ms     | ~1 ms (< 2%) |

The `memset` cost of zeroing array elements is completely hidden by disk I/O
and (in gz mode) compression time.

## What is and is not sanitized

| HPROF content                        | Result         |
|--------------------------------------|----------------|
| `PRIM_ARRAY_DUMP` element bytes      | **zeroed**     |
| `INSTANCE_DUMP` primitive fields     | preserved      |
| `INSTANCE_DUMP` reference fields     | preserved      |
| `OBJ_ARRAY_DUMP` element IDs         | preserved      |
| `UTF8` / string content              | preserved      |
| Object graph / class metadata        | preserved      |

If you need to zero scalar fields too, `hprof-redact --complete` covers that
path as a post-process step.

## Verified on

SapMachine 25, aarch64 macOS Sequoia.

## Constraints and limitations

- G1 GC only — the agent patches `G1CollectedHeap`-adjacent VM operations; not
  tested with other collectors.
- SIP and `vm_protect` — the `VtablePatch` approach writes to `__DATA_CONST`
  pages, which requires `vm_protect(RWX)`.  On machines where SIP prevents this
  (locked-down CI runners), the patch will fail and the dump will proceed
  unmodified.
- Scalar fields are not zeroed — only `PRIM_ARRAY_DUMP` element bytes.
- Vtable slot numbers are verified on SapMachine 25 aarch64; they may differ
  on other JVM builds.  `DumpWriter` struct offsets are discovered at runtime
  (see above) and need no rebuild per JVM.
- Concurrent external dump requests are not assumed to run truly in parallel.
  On this JVM, concurrent `jcmd GC.heap_dump` launches were observed to produce
  either one attach-layer rejection or serialized successful dump sessions.
  The sanitizer regression test enforces that every successful outcome remains
  sanitized.
- The agent refuses a second in-process heap dump while one sanitized
  session is still active or still completing its file merge. This prevents
  mixed `jcmd` / MXBean races from reaching HotSpot merge code with a
  partially initialized sanitizer session.
- Loading the agent twice (`-agentpath:...` given twice) is rejected: the
  second instance cannot find its vtable slots (the first already patched
  them), reports the failure, rolls back, and the JVM refuses to start.
  Do not load it twice.
- `zeroedArrays`/`zeroedBytes` JNI counters are cumulative process-wide
  totals; only blocks that actually contained non-zero data are counted
  (the merge phase re-walks already-sanitized chunk bytes without
  re-counting).
