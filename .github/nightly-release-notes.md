> [!CAUTION]
> **🧪 EXPERIMENTAL — research code that monkey-patches HotSpot internals. It can silently do nothing or crash the JVM. Not for production.**

Pre-release nightly built from `main` @ [`@SHA_SHORT@`](https://github.com/parttimenerd/native-java-agent-hacks/commit/@SHA@) on @DATE@, built and tested with JDK @JDK@ on macOS aarch64 and Linux x86_64. Verified on HotSpot JDK 25 and the latest JDK release (OpenJDK / SapMachine) only.

## Quick start

Download the files you need into one directory. Examples use the macOS file names; on Linux use the `-x86_64-linux.so` file instead. On macOS, clear the download quarantine once: `xattr -d com.apple.quarantine lib*.dylib`

**heap-dumper-sanitizer** zeroes every primitive array (including `String` contents) in HPROF dumps while they are written. Load it at startup, then dump as usual (also works with `-gz=1`, `dumpHeap()` and `-XX:+HeapDumpOnOutOfMemoryError`):

```sh
java -agentpath:$PWD/libheap_dumper_sanitizer-aarch64-apple-darwin.dylib -jar app.jar
jcmd <pid> GC.heap_dump /tmp/x.hprof
```

**tty-capture** captures HotSpot's internal tty output (`-XX:+PrintCompilation`, SIGQUIT thread dumps, ...). Add `capture_ul` to include `-Xlog` output:

```sh
# gzip file log_file_<date>_<time>_<pid>.gz in the working directory (read with gunzip -c)
java -agentpath:$PWD/libtty_compressor-aarch64-apple-darwin.dylib -XX:+PrintCompilation -jar app.jar
# live view at http://127.0.0.1:7655 (binds 127.0.0.1; bind=<ipv4> changes that, no auth/TLS)
java -agentpath:$PWD/libtty_ws-aarch64-apple-darwin.dylib=port=7655 -XX:+PrintCompilation -jar app.jar
# JFR events me.bechberger.TtyLog
java -agentpath:$PWD/libtty_jfr-aarch64-apple-darwin.dylib -XX:StartFlightRecording=filename=out.jfr -XX:+PrintCompilation -jar app.jar
jfr print --events me.bechberger.TtyLog out.jfr
```

**gc-toggle** suppresses and re-enables G1 GC pauses at runtime from Java (`GcToggle.disable()`, `GcToggle.enable()`). It must be loaded at startup, and `GcToggle.class` must be on the class path:

```sh
java -agentpath:$PWD/libgc_toggle-aarch64-apple-darwin.dylib -cp . MyApp   # MyApp calls GcToggle.disable()/enable()
```

Each agent's README is attached (`*-README.md`) with all options and caveats.

## Platform suffixes

| Platform | Suffix |
|---|---|
| macOS aarch64 | `-aarch64-apple-darwin.dylib` |
| Linux x86_64 | `-x86_64-linux.so` |

License: GPL-2.0-only (`LICENSE`, `NOTICE` attached; source in the repository).

Everything else (other agents, techniques, build instructions): see the [repository README](https://github.com/parttimenerd/native-java-agent-hacks#readme).
