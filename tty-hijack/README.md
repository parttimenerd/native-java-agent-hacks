# tty-hijack

Intercepts all JVM diagnostic output flowing through the global `tty` stream
(`defaultStream`) and writes it to a gzip-compressed log file on VM exit.

## What it captures

Every string the JVM writes through its internal `tty` global — the same stream
used by `-XX:+PrintCompilation`, `-Xlog:gc`, safepoint logs, deoptimization
notices, and any `tty->print_cr(...)` call in HotSpot source. Normal Java
`System.out` / `System.err` bypass `tty` entirely and are unaffected.

Example of what ends up in the gz file:

```
25   54       3       java.lang.Math::min (11 bytes)
26   68       4       java.lang.String::charAt (25 bytes)
[0.042s][info][gc] GC(0) Pause Young (Normal) (G1 Evacuation Pause) 12M->4M 3ms
```

## Technique: per-instance vtable swap

`defaultStream` is a heap-allocated C++ object. Every C++ virtual call on it
goes through its *vtable* — an array of function pointers stored in read-only
memory. The trick:

1. **Find the stream.** Resolve the non-exported `_tty` symbol in `libjvm` via
   Mach-O `LC_SYMTAB` scanning (the `hp::find_symbol` helper from
   `hotpatch.h`). Dereference it to get the live `outputStream*`.

2. **Copy-on-write the vtable.** `hp::InstanceVtablePatch` `malloc`s a private
   copy of the original vtable (32 slots), patches slot 1
   (`defaultStream::write(const char*, size_t)`) to point at `hooked_write`,
   then atomically writes the copy's address into the stream object's vptr
   field. All other `defaultStream` instances (there are none) keep the
   original vtable untouched.

3. **Hook.** `hooked_write` buffers every write into an in-memory `LogBuffer`,
   optionally prefixes stderr with a yellow `[TTY-HIJACK]` tag, then calls
   through to the original `write` so JVM output still appears normally.

4. **Flush on exit.** On `VMDeath` and agent unload/removal, the buffer is
   compressed with zlib level 9 and written to `tty_hijack_<pid>.log.gz` in
   the configured directory.

```
defaultStream object (heap):
  vptr ──→ [original vtable copy in malloc'd memory]
               slot 0: destructor
               slot 1: hooked_write  ← patched
               slot 2: ...

hooked_write:
  append to LogBuffer
  optionally print [TTY-HIJACK] prefix to stderr
  call original write (pass-through)
```

The vptr swap is a single 8-byte store — no `vm_protect`, no safepoint, no
JVMTI instrumentation APIs. Reverting swaps the vptr back atomically.

### Why per-instance, not global vtable patch?

Patching the *shared* vtable in `__DATA_CONST` would intercept all
`outputStream` subclasses (file streams, string streams, etc.), not just the
`tty` singleton. The per-instance copy isolates the hook precisely.

### Drawback: deadlock risk

`hooked_write` holds `g_lock` while calling the original `write`. If any code
path called from within `write` itself tries to write to `tty` (e.g. a GC
log triggered by the `malloc` inside `LogBuffer::append`), it will deadlock.
The current implementation avoids this by pre-allocating the buffer at startup
and growing it with `realloc` rather than fresh `malloc`.

## Build

```sh
make          # builds libtty_hijack.dylib + Test.class
```

**Requires:** zlib (`-lz`, present on macOS by default).

## Run

```sh
# With yellow [TTY-HIJACK] prefixes on stderr + gz file on exit
java -agentpath:$PWD/libtty_hijack.dylib \
     -XX:+PrintCompilation \
     -Xlog:gc:stderr \
     -cp . TtyDemo

# Quiet mode: no prefix, just write the gz file silently
java -agentpath:$PWD/libtty_hijack.dylib=quiet \
     -XX:+PrintCompilation \
     -Xlog:gc:stderr \
     -cp . TtyDemo

# Custom output directory
java -agentpath:$PWD/libtty_hijack.dylib=logdir=/tmp \
     -cp . TtyDemo
```

## Test

```sh
make test
```

Runs `TtyDemo` with `-XX:+PrintCompilation`, checks that a gz file was
created, and prints its first 10 decompressed lines. Expected output:

```
Built: libtty_hijack.dylib
tty_hijack: installed (slot 1 → hooked_write, orig=0x...)
=== TtyDemo starting ===
=== TtyDemo done ===
tty_hijack: wrote N bytes (M raw) to ./tty_hijack_<pid>.log.gz
-rw-r--r--  1 ...  1.1K  tty_hijack_<pid>.log.gz
--- first 10 lines of captured log ---
  7       3       java.lang.String::coder (15 bytes)
  8       3       java.lang.String::length (11 bytes)
  ...
```

## Options

| Option | Default | Description |
|---|---|---|
| `logdir=<path>` | `.` (cwd) | Directory to write the `.log.gz` file |
| `quiet` | off | Suppress the yellow `[TTY-HIJACK]` stderr prefix |

Multiple options are comma-separated:
```
-agentpath:libtty_hijack.dylib=logdir=/tmp,quiet
```

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia.
`defaultStream` vtable slot 1 = `write(const char*, size_t)`.
Slot numbers are version-specific — verify with `nm` + `lldb` if the JVM
version differs (see `hotpatch/README.md`).
