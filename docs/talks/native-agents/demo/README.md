# Demo kit for "Native Java Agents"

Terminal demos for the talk, one script per demo in `demos/<name>.sh`, run through one dispatcher.
Slides: `../` (Slidev deck). Casts (fallbacks played from the slides): `../public/casts/`.

## Cheat sheet

```bash
cd docs/talks/native-agents/demo
source demo-completion.zsh     # optional: ./demo.sh <TAB>
./demo.sh setup                # before the talk: check tools, clean stale dumps, build all agents
./demo.sh --list               # demo names + descriptions
./demo.sh d03-gc-toggle        # run one demo; each command is shown big, Enter runs it
AUTO=1 ./demo.sh t2-hello-patch   # no waiting, commands typed out (what record-casts.sh uses)
./demo.sh build                # (re)build every agent used by the talk
./record-casts.sh              # re-record all casts (or: ./record-casts.sh t2 d03); needs asciinema
```

## Demos

| name | what |
|---|---|
| d01-heap-redact | heap-dumper-sanitizer: secrets redacted from a heap dump |
| d02-logs-to-jfr | tty-capture: JDK logging into JFR events |
| d03-gc-toggle | gc-toggle: GC off at runtime, heap fills, GC back on |
| t1-vmstructs | vmstructs-probe: `gHotSpotVMStructs` and `find_symbol` |
| t2-hello-patch | hello-patch: shared vtable patch |
| t3-thread-hider | thread-hider: per-instance vtable patch |
| t4-instruction-hooks | instruction-hooks: template interpreter table patch |
| t5-math-live | math-live: `Method*` surgery |
| t6-inline-patch | inline trampoline (safepoint-logger or metaspace watch) |

## Writing a demo script

`demos/<name>.sh` is sourced by `demo.sh` and defines `DESC="one line"` and `demo_run()`. Helpers:
`header "title"`, `say "comment"`, `run "command" [seconds-after]`. Commands run from the repo root.
After adding a demo, add it to the `CASTS` table in `record-casts.sh`.

## Hygiene

`cast-markers.py` adds chapter markers and rewrites the repo path, any `/Users/<name>` or `/home/<name>`
path and the host name in the recordings; check a new cast with `grep -c /Users file.cast` before committing it.
`slides.public.md` and `dist/` in `../` are generated and ignored.
