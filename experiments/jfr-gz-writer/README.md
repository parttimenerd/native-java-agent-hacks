# jfr-gz-writer

Intercepts JFR chunk writes and produces a gzip-compressed `.jfr.gz` recording.
The raw uncompressed chunk file is never populated with bulk event data on disk
from the agent's perspective — all event bytes are captured via a `dup()`'d fd
after JFR finalizes the chunk.

## How it works

Hooks `JfrSafepointWriteVMOperation::doit` (vtable slot 0) via `hp::VtablePatch`.
On the first `doit` invocation, the agent `dup()`s the JfrChunkWriter's fd (at
`+72`), determines the chunk file path via `fcntl(F_GETPATH)`, then spawns a
joinable background thread that polls `JfrChunkWriter.fd` until it becomes `-1`
(the chunk is fully written and closed by `JfrChunkWriter::close()`). The thread
then reads the completed chunk and compresses it to `<path>.gz` via zlib.

On VMDeath the background thread is signalled to stop and joined before JFR tears
down its internal structs, preventing use-after-free.

## Usage

```bash
java -agentpath:libjfr_gz_writer.dylib=output=/path/to/recording.jfr.gz \
     MyApp
```

Agent options (comma-separated):

- `output=<path>` — write gz to this fixed path (default: `<jfr_chunk_path>.gz`)
- `info` / `debug` — increase logging verbosity

## Verified on

SapMachine 25 aarch64 macOS Sequoia.
