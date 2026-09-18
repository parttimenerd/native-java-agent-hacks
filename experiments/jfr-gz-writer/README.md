# jfr-gz-writer

Intercepts JFR chunk writes and produces a gzip-compressed `.jfr.gz` recording.
The raw uncompressed chunk file is never populated with bulk event data on disk
from the agent's perspective — all event bytes are captured via a `dup()`'d fd
after JFR finalizes the chunk.

## How it works

Hooks two vtable slots via `hp::VtablePatch`:

- **`JfrSafepointWriteVMOperation::doit`** (slot 0) — fires during each periodic
  JFR flush. On the first invocation per chunk the agent `dup()`s the
  JfrChunkWriter fd (`+72`), resolves the chunk file path via `fcntl(F_GETPATH)`,
  and stores the task in a pre-allocated static struct (no heap allocation at
  safepoint).

- **`JfrSafepointClearVMOperation::doit`** (slot 0) — fires after
  `post_safepoint_write` has called `JfrChunkWriter::close()`, so the chunk is
  fully written. This hook `sem_post()`s a semaphore to wake the compressor
  thread immediately — no polling required.

A single persistent compressor thread (started at `VMInit`, joined at `VMDeath`)
blocks on `sem_wait`. On wake it reads the completed chunk via the dup-fd and
gzip-compresses it to `<path>.gz` via zlib.

## Usage

```bash
java -agentpath:libjfr_gz_writer.dylib=output=/path/to/recording.jfr.gz \
     MyApp
```

Agent options (comma-separated):

- `output=<path>` — write gz to this fixed path (default: `<jfr_chunk_path>.gz`)
- `info` / `debug` — increase logging verbosity

## Benchmark

Compare compressed vs uncompressed size against a [Renaissance](https://renaissance.dev) workload:

```bash
make bench                              # default: scrabble x3
make bench BENCH_SUITE=dec-tree BENCH_REPS=5
make bench RENAISSANCE_JAR=/path/to/renaissance.jar BENCH_SUITE=scrabble
```

Example output (scrabble x3, SapMachine 25 aarch64):

```
  plain .jfr   :      122,164 bytes  (0.12 MB)
  agent .jfr.gz:       33,969 bytes  (0.03 MB)
  ratio        : 27.8%  (72.2% saved)
```

## Verified on

SapMachine 25 aarch64 macOS Sequoia.
