# jfr-gz-writer

Intercepts JFR chunk writes and produces a compressed recording without writing
uncompressed event bytes to disk. All event bytes are captured from a `dup()`'d fd
after JFR finalizes each chunk, then compressed in a background thread.

## How it works

Hooks two vtable slots in `libjvm` via `hp::VtablePatch`:

- **`JfrChunkWriter::close`** (`hp::InlinePatch`) — every chunk close,
  periodic rotation and the final `rec.close()`. At entry the chunk fd is still
  open: the agent `dup()`s it, resolves the chunk path (`F_GETPATH` on macOS,
  `/proc/self/fd` on Linux) and enqueues a task from a static pool (no heap
  allocation at the safepoint; up to 16 chunks in flight).
- **`JfrSafepointWriteVMOperation::doit`** (vtable slot 0) — periodic flush;
  enqueues the open chunk of `JfrRepository::chunkwriter()` the same way, in
  case the inline patch could not be installed.
- **`JfrSafepointClearVMOperation::doit`** (vtable slot 0) — fires after the
  chunk was closed; wakes the compressor thread.

A single compressor thread (started at `VMInit`, joined at `VMDeath`) drains
the queue, compressing every chunk whose fd field reads -1 (closed). It wakes
at least every 50 ms. If no hook queued anything, shutdown falls back to
compressing the newest chunk in the JFR repository (`$TMPDIR/*_<pid>/`) or the
`filename=` file.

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

### No hard-coded offsets

`JfrChunkWriter` is not in `gHotSpotVMStructs`. Instead of a fixed offset for
its `int` fd field, the agent scans the object's int fields once for the one
holding an open descriptor of a `*.jfr` file and caches that offset (logged as
`JfrChunkWriter fd field discovered at +N`; N = 72 on SapMachine 25).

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

Dependencies: `zlib`, `zstd` (macOS: `brew install zstd`; Ubuntu:
`apt install zlib1g-dev libzstd-dev`). Override the zstd location with
`make ZSTD_PREFIX=/usr`.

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
