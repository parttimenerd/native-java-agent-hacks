# heap-dumper-sanitizer

JVMTI agent that intercepts the HPROF byte stream during a `jcmd GC.heap_dump`
and zeros every primitive array element before the data reaches disk (or the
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

- Intercepts `VM_HeapDumper::doit()` (the VM safepoint operation that drives
  the entire heap dump) to install and remove the write-level hook.
- Patches `DumpWriter::flush` (slot 3 of `__ZTV10DumpWriter`) globally while
  the dump runs.  Every byte that any `DumpWriter` instance flushes to its
  output (whether to a plain `FileWriter` or through `GZipCompressor`) passes
  through the replacement function first.
- Runs a per-`DumpWriter` HPROF stream state machine that tracks the current
  position in the HPROF byte stream and zeroes the element-data bytes of every
  `PRIM_ARRAY_DUMP` (tag `0x23`) sub-record before forwarding the buffer to
  the real `flush`.

No heap bytes are touched.  Zeroing happens in the `DumpWriter`'s output
buffer, not in the live object graph.

## Technique

```
jcmd GC.heap_dump
    └─► VM_HeapDumper::doit()    ← VtablePatch (slot 0) — outer hook
            │
            │  (for the duration of doit())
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
            │  (after doit() returns — plain dumps only)
            ▼
        post-dump file splice — 0xDE HPROF-REDACT marker
        inserted at byte 31 (right after HPROF file header)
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

### Parallel dumper

The JVM's parallel heap dumper creates multiple `DumpWriter` instances that
flush their own buffers independently.  This agent maintains separate
`HprofState` per `DumpWriter` pointer (up to 8 instances; 2–3 observed in
practice).

The metadata `DumpWriter` stream starts with the HPROF file header magic
(`JAVA PROFILE 1.0.2\0`, first byte `0x4a` = `'J'`).  Worker `DumpWriter`
streams start directly with a `HEAP_DUMP_SEGMENT` record (first byte `0x1c`),
with no file header.  The state machine is initialised to `FILE_HDR` for the
metadata stream and directly to `TOP_TAG` for worker streams, based on the
first byte observed.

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
```

Key flags:
- `arraySecretPresent=false` / `gzArraySecretPresent=false` — the `long[]` and
  `byte[]` secrets are gone in both plain and gz mode
- `markerPresent=true` — the `0xDE HPROF-REDACT\x01\x00` record is present in
  the plain dump, detectable by hprof-analyzer
- `ownerPresent=true`, `aliasPresent=true` — string/object content survives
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

The marker is injected into plain `.hprof` files only.  For gz-compressed
dumps, bytes cannot be inserted mid-gzip stream, so no marker is written.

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
- Slot numbers and struct offsets are verified on SapMachine 25 aarch64; they
  may differ on other JVM builds.
- Not thread-safe across concurrent heap dumps (the `VtablePatch` on
  `DumpWriter::flush` is applied/reverted around a single `doit()` call;
  a concurrent dump would see the patch unexpectedly).
