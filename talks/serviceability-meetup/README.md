# Serviceability Meetup — Exploring Ideas with Native Java Agents (5 min)

Nine short slides plus two live demos: **tty-capture** (JDK logs as JFR events) and
**heap-dumper-sanitizer** (heap dumps without secrets).

```sh
npm install && npm run dev       # slides (press p for presenter view with notes)
./demo.sh build                  # once: build agents, compile Checkout.java into /tmp/meetup-demo
./demo.sh tty                    # demo 1 — Enter runs the next step
./demo.sh heap                   # demo 2
./demo.sh ws                     # bonus: live view at http://127.0.0.1:7655 (Ctrl-C)
AUTO=1 ./demo.sh                 # rehearsal without pauses (~2 s)
```

Works on macOS aarch64 and Linux x86_64 with JDK 25+ (`java`, `jcmd`, `jfr`
on `PATH`).

## Timing (5:00)

| Time | Slide / demo |
|---|---|
| 0:00 | 1 — Title |
| 0:15 | 2 — Problem: changing the JDK is hard; GC/JIT logs go to stdout, not JFR |
| 0:50 | 3 — **Make the native agent intrusive** (bold) |
| 1:10 | 4 — Precedent: async-profiler's own AsyncGetCallTrace (VMStructs walker) |
| 1:35 | 5 — tty-capture explainer → **Demo 1** `./demo.sh tty` |
| 3:05 | 6 — heap-dumper-sanitizer explainer → **Demo 2** `./demo.sh heap` |
| 4:30 | 7 — **Limitations** (bold) |
| 4:45 | 8 — **Risks** (bold) |
| 5:00 | 9 — Discussion (three questions, one per click) |

Over time? Skip the last two demo steps (`verify_hprof.py`, `ls -lh`), and
say the limitations and risks in one breath, or skip the async-profiler slide.

## What the audience should see

- Demo 1: `Checkout::price` compilation lines on the console, then the same
  lines as `me.bechberger.TtyLog` events, then GC log lines with
  `level = "info"`, `area = "gc"`.
- Demo 2: `4111-1111-1111-1111` in `plain.hprof`, `(not found)` in
  `sanitized.hprof`, `verify_hprof.py` ending in `SANITIZED`, both files the
  same size.

Fallback if something breaks: the expected output is in
`tty-capture/README.md` (tty_jfr section) and
`experiments/heap-dumper-sanitizer/README.md` (Quick start).
