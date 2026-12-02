# jfr-gz-writer

Intercepts JFR chunk writes and produces a compressed recording without writing
uncompressed event bytes to disk. All event bytes are captured from a `dup()`'d fd
after JFR finalizes each chunk, then compressed in a background thread.

## How it works

Hooks two vtable slots in `libjvm` via `hp::VtablePatch`:

- **`JfrSafepointWriteVMOperation::doit`** (slot 0) — fires during each periodic
  JFR flush. The agent `dup()`s the JfrChunkWriter fd (`+72`), resolves the chunk
  file path via `fcntl(F_GETPATH)`, and enqueues a compression task into a static
  pool (no heap allocation at safepoint). Up to 16 chunks can be in-flight
  simultaneously.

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

### Compression options

| `compress=` value | Algorithm | Notes |
|-------------------|-----------|-------|
| `gz` | gzip level 6 | Fast; universally readable |
| `gz9` | gzip level 9 | Slightly better ratio, same tooling **(default)** |
| `zstd` | zstd default level (3) | Fast; similar ratio to gz on JFR data |
| `zstdmax` | zstd max level | Best standalone ratio; ~25% of original for typical JFR |

Both gzip modes use `Z_FILTERED` strategy, which improves ratio on structured binary
data (JFR uses varint encoding heavily).

Both zstd modes buffer the full chunk in RAM before compressing. For large recordings
with many small chunks this is fine; for extremely large single chunks (>512 MB) the
memory cost may matter.

### Typical results

Quick benchmark (scrabble×10, ~120 KB plain JFR, SapMachine 25 aarch64 macOS):

```
  algorithm               compressed       size    ratio        saving   cmp speed
  --------------------  ------------  ---------  -------  ------------  ----------
  plain .jfr                 122,666    0.12 MB  (baseline)
  gzip-9                      35,961    0.03 MB    29.3%    70.7% saved     23 MB/s
  zstd-max                    31,409    0.03 MB    25.6%    74.4% saved      4 MB/s
```

For longer recordings (tens of MB), zstd-max converges to roughly 20-25% of the
original. gzip-9 compresses faster because it streams data while zstd-max buffers
the whole chunk before compressing.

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
# gzip level 9 — default, universally readable output
java -agentpath:/path/to/libjfr_gz_writer.dylib=output=/tmp/recording.jfr.gz \
     MyApp

# zstd max level — best standalone ratio
java -agentpath:/path/to/libjfr_gz_writer.dylib=compress=zstdmax,output=/tmp/recording.jfr.zst \
     MyApp

# Verbose logging to diagnose chunk flow
java -agentpath:/path/to/libjfr_gz_writer.dylib=info,output=/tmp/recording.jfr.gz \
     MyApp
```

### Agent options (comma-separated)

| Option | Description |
|--------|-------------|
| `output=<path>` | Write compressed output to this fixed path. Default: appends `.gz` or `.zst` to the JFR chunk path |
| `compress=gz` | gzip level 6 |
| `compress=gz9` | gzip level 9 **(default)** |
| `compress=zstd` | zstd default level (3) |
| `compress=zstdmax` | zstd max level |
| `level=N` | Override zstd compression level explicitly |
| `info` | Enable info logging |
| `debug` | Enable debug logging |

## Build

```bash
cd experiments/jfr-gz-writer
make
```

Dependencies: `zlib`, `zstd` (Homebrew: `brew install zstd`).

## Smoke test

```bash
make test
# Expected: PASS: jfr-gz-writer
```

## Benchmarks

Requires the [Renaissance](https://renaissance.dev/) benchmark jar. Set `RENAISSANCE_JAR`:

```bash
# Quick comparison — scrabble×10 (~30 s)
make bench-quick RENAISSANCE_JAR=/path/to/renaissance.jar

# Full Renaissance suite (~20-40 min)
make bench RENAISSANCE_JAR=/path/to/renaissance.jar
```

> **Note:** 9 Spark/Chronicle benchmarks (`page-rank`, `movie-lens`, `chi-square`,
> `db-shootout`, `dec-tree`, `naive-bayes`, `als`, `log-regression`, `gauss-mix`)
> fail with `IllegalAccessError` on JDK 25. This is expected and does not affect the
> agent — the remaining benchmarks run successfully.

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
