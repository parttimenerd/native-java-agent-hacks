# handshake-watch

**Times and counts all-threads JVM handshakes.** A "handshake all threads"
operation stops every Java thread at a safepoint to run a closure on each one —
used by JVMTI stack sampling, JFR's sampler and periodic tasks, deferred nmethod
flushing, and more.  Each one is a global pause source.  This agent shows how
many occur and how long the longest takes, which is what you want when
diagnosing mysterious latency spikes *under observability load* (JFR/JVMTI
sampling active).

## What it does

```
$ java -XX:StartFlightRecording=... -agentpath:libhandshake_watch.dylib -cp . YourApp
...
[handshake-watch] 5 all-threads handshakes, 0.07 ms total, max 0.03 ms
```

On a plain run with no JFR/JVMTI sampling the count is typically 0 — handshakes
are driven by observability subsystems, so enable JFR or a sampler to see them.

## Technique

`hp::VtablePatch` on `VM_HandshakeAllThreads::doit` (a concrete `VM_Operation`,
`__ZTV22VM_HandshakeAllThreads`).  The slot index is resolved at load time via
`hp::find_vtable_slot`.  `doit` runs on the VMThread **at a safepoint**, so the
replacement is strictly async-signal-safe (rule 8): `clock_gettime` + atomic
counters and a lock-free max only — no allocation, no JVM calls.  The original
`doit` is called through unchanged.  The patch reverts on VMDeath and
Agent_OnUnload via `g_ctx.shutdown()`.

## Build & run

```
make            # builds libhandshake_watch.dylib + HandshakeDemo.class
make test       # smoke run (JFR drives handshakes, recording routed to a tmp dir)
make check      # asserted self-check (prints PASS: handshake-watch)
```

The Makefile routes the JFR recording/repository into a unique `HP_TMP_ROOT`
scratch dir so no `hotspot-pid-*.jfr` artifact is left in the repo.

## Options

`quiet` | `verbose` (verbose logs each handshake's duration as it happens).

Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
