# handshake-watch

**Times and counts all-threads JVM handshakes.** A "handshake all threads"
operation runs a closure on every Java thread, coordinated by the VMThread —
used by deoptimization after class-hierarchy changes, JFR, JVMTI, monitor
deflation, and more.  Each one briefly stops every thread.  This agent shows how
many occur and how long the longest takes, which is what you want when
diagnosing mysterious latency spikes *under observability load* (JFR/JVMTI
sampling active).

## What it does

```
$ java -XX:StartFlightRecording=... -agentpath:libhandshake_watch.dylib -cp . YourApp
...
[handshake-watch] 5 all-threads handshakes, 0.07 ms total, max 0.03 ms
```

A trivial program usually triggers none. `HandshakeDemo` deterministically
causes one: it JIT-compiles a method under a class-hierarchy assumption and then
loads a second subclass, which forces a deoptimization handshake. JFR adds more.

## Technique

`hp::VtablePatch` on `VM_HandshakeAllThreads::doit` (a concrete `VM_Operation`,
`__ZTV22VM_HandshakeAllThreads`).  The slot index is resolved at load time via
`hp::find_vtable_slot`.  `doit` runs on the VMThread inside a VM operation, so
the replacement is strictly async-signal-safe (rule 8): `clock_gettime` + atomic
counters and a lock-free max (plus, in verbose mode, `snprintf` into a stack
buffer + `write(2)`) — no stdio locks, no allocation, no JVM calls.  The original
`doit` is called through unchanged.  The patch reverts on VMDeath and
Agent_OnUnload via `g_ctx.shutdown()`.

## Build & run

```
make            # builds libhandshake_watch.dylib + HandshakeDemo.class
make check      # asserts >= 1 handshake from HandshakeDemo (prints PASS: handshake-watch)
make test       # same as check
```

## Options

`quiet` | `verbose` (verbose logs each handshake's duration as it happens:
`handshake-watch: handshake took 21 us`).

Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
