# jfr-gz-writer

Intercepts JFR chunk writes and produces a compressed recording without writing
uncompressed event bytes to disk. All event bytes are captured via a `dup()`'d fd
after JFR finalizes each chunk.

## How it works

Hooks two vtable slots in `libjvm` via `hp::VtablePatch`:

- **`JfrSafepointWriteVMOperation::doit`** (slot 0) — fires during each periodic
  JFR flush. The agent `dup()`s the JfrChunkWriter fd (`+72`), resolves the chunk
  file path via `fcntl(F_GETPATH)`, and enqueues a task into a static pool (no heap
  allocation at safepoint). Up to 16 chunks can be in-flight simultaneously.

- **`JfrSafepointClearVMOperation::doit`** (slot 0) — fires after
  `post_safepoint_write` calls `JfrChunkWriter::close()`. Signals the compressor
  thread immediately via `pthread_cond_signal`.

A single persistent compressor thread (started at `VMInit`, joined at `VMDeath`)
drains the task queue. It uses `pthread_cond_timedwait` with a 50 ms timeout to
also catch the final chunk from `rec.close()`, which does not trigger `Clear::doit`.

At `VMDeath`, the agent logs a session summary:

```
jfr-gz-writer: session total — 12 chunks, 4194304 → 891234 B, 21.3% (78.7% saved)
```

### Compression approaches

| Option | Algorithm | Notes |
|--------|-----------|-------|
| `compress=gz` | gzip level 6 | Good ratio, universally readable, streaming |
| `compress=gz9` | gzip level 9 | Slightly better ratio, same tooling **(default)** |
| `compress=zstd` | zstd level 3 | Fast; worse ratio than gz on JFR without a dict |
| `compress=zstdmax` | zstd max level | Best standalone ratio |
| `compress=zstdmax,dict=<path>` | zstd + dictionary | **Best ratio overall** — 10-15 pp better than zstdmax |

Both gzip modes use `Z_FILTERED` strategy, which improves ratio on structured binary
data (JFR uses varint encoding heavily).

For zstd, a pre-trained dictionary dramatically improves ratio on the small-to-medium
chunk sizes typical of JFR (50–500 KB). Train once, reuse across runs.

### Object layout (SapMachine 25 aarch64, disassembly-verified)

```
JfrChunkWriter:
  +72: int fd          ← set to -1 when chunk is closed
  +80: JfrChunk*       ← path() returns const char*

JfrSafepointWriteVMOperation:
  +16: JfrRecorderService*
         +32: JfrStorage*
                +32: JfrChunkWriter*
```

## Usage

```bash
# gzip level 9 (default)
java -agentpath:libjfr_gz_writer.dylib=output=/path/to/recording.jfr.gz \
     MyApp

# zstd with pre-trained dictionary (best ratio)
java -agentpath:libjfr_gz_writer.dylib=compress=zstdmax,dict=/path/to/jfr.dict,output=/path/to/recording.jfr.zst \
     MyApp
```

### Agent options (comma-separated)

| Option | Description |
|--------|-------------|
| `output=<path>` | Write all chunks to this fixed path. Default: `<chunk_path>.gz` or `.zst` |
| `compress=gz` | gzip level 6 |
| `compress=gz9` | gzip level 9 **(default)** |
| `compress=zstd` | zstd default level (3) |
| `compress=zstdmax` | zstd max level |
| `dict=<path>` | Load a pre-trained zstd dictionary (zstd only) |
| `level=N` | Override zstd compression level explicitly |
| `info` | Enable info logging |
| `debug` | Enable debug logging |

## Benchmarks

### Training a dictionary

```bash
make train-dict                          # uses scrabble x10 as training data
make train-dict BENCH_SUITE=dotty        # richer event variety
```

This runs a plain JFR recording, splits it into 4 KB blocks, and trains a 128 KB
zstd dictionary via `zstd --train`. The dictionary is saved to `/tmp/jfr-gz-dict.zstd`
by default (override with `DICT_OUT=<path>`).

### Quick single-benchmark comparison

```bash
make bench-quick                              # scrabble x10
make bench-quick BENCH_SUITE=dotty BENCH_REPS=5
make bench-quick DICT_OUT=/tmp/jfr-gz-dict.zstd   # include dict variant
```

### Full Renaissance suite

Runs all 25 benchmarks at their default repetition counts (takes 20-40 min):

```bash
make bench
make bench DICT_OUT=/tmp/jfr-gz-dict.zstd   # include dict variant
```

> **Note:** 9 Spark/Chronicle benchmarks (`page-rank`, `movie-lens`, `chi-square`,
> `db-shootout`, `dec-tree`, `naive-bayes`, `als`, `log-regression`, `gauss-mix`)
> fail with an `IllegalAccessError` on JDK 25 due to module access restrictions
> (`sun.nio.ch.DirectBuffer`). This is expected and does not affect the agent —
> the remaining 16 benchmarks run successfully and the BENCH result line is
> written after the full run completes.

### Results

Quick benchmark (scrabble x10, 122 KB plain JFR, SapMachine 25 aarch64 macOS Sequoia):

```
  algorithm               compressed       size    ratio        saving   cmp speed
  --------------------  ------------  ---------  -------  ------------  ----------
  plain .jfr                 122,666    0.12 MB  (baseline)                — MB/s
  gzip-9                      35,961    0.03 MB    29.3%    70.7% saved     23 MB/s
  zstd-max                    31,409    0.03 MB    25.6%    74.4% saved      4 MB/s
  zstd-dict                   17,763    0.02 MB    14.5%    85.5% saved      6 MB/s
```

Key observations:
- **zstd-dict** reduces to 14.5% of original size — 11 pp better than zstd-max
  alone, because the dictionary encodes JFR structural patterns (event type IDs,
  varint sequences, metadata headers) shared across all chunks.
- **gzip-9 compresses faster** than zstd-max because gzip streams the data while
  zstd buffers the whole chunk in RAM before compressing. For large chunks
  (multi-MB long recordings) the gap narrows.
- **zstd default (level 3) is worse than gzip-6** without a dictionary — zstd's
  fast levels trade ratio for throughput and don't help on the short-window
  JFR binary format. Always use a dictionary with zstd on JFR data.

## Verified on

SapMachine 25 aarch64 macOS Sequoia.
