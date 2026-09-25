# dcmd-policy

Unified policy layer for operator-facing `jcmd` / attach diagnostic commands.
One agent, one X-macro command table, one per-command policy configuration —
the single place to express "who may run what, how often" for the expensive
attach surface.

Supersedes the one-command-per-agent guard family:
`heap-dump-policy-guard`, `thread-dump-to-file-guard`, `jfr-start-policy-guard`
and `explicit-gc-rate-limiter`.

## Configuration

```
-agentpath:libdcmd_policy=<name>=<policy>[,<name>=<policy>...]
```

| `<name>` | jcmd command | Slot patched (when configured) |
|---|---|---|
| `system_gc` | `GC.run` | `SystemGCDCmd::execute` (slot 2) |
| `heap_dump` | `GC.heap_dump` | `HeapDumpDCmd::execute` (slot 2) |
| `thread_dump` | `Thread.print` | `ThreadDumpDCmd::execute` (slot 2) |
| `thread_dump_to_file` | `Thread.dump_to_file` | `ThreadDumpToFileDCmd::execute` (slot 2) |
| `jfr_start` | `JFR.start` | `JfrDCmd::execute` (inherited) |
| `jfr_dump` | `JFR.dump` | `JfrDCmd::execute` (inherited) |

Policies:

| Policy | Effect |
|---|---|
| `allow` | forward, count only |
| `audit` | forward, count, log `before`/`after` with request source (AttachAPI / MBean / Internal) |
| `refuse` | count + log, never forward — the command has no side effects; jcmd still gets a reply |
| `rate-limit:<ms>` | allow at most one execution per window (default 60000 ms); repeats inside the window are refused |

**Commands not mentioned in the options are left completely untouched** — their
vtable slots are not even patched.

Example — production-paranoid profile:

```
-agentpath:libdcmd_policy=system_gc=rate-limit:60000,heap_dump=refuse,thread_dump_to_file=audit,jfr_start=refuse,jfr_dump=rate-limit:60000
```

## Demo

`make test` runs four policies in one JVM:

- `system_gc=rate-limit:4000` — two `jcmd GC.run` calls → one allowed, one blocked
- `heap_dump=refuse` — `jcmd GC.heap_dump` → blocked, no HPROF file
- `jfr_start=refuse` — `jcmd JFR.start` → blocked
- `thread_dump_to_file=audit` — `jcmd Thread.dump_to_file` → forwarded, log line, file written

The demo reads the native `policySummary()` counter line and asserts:

```
DCMD-POLICY system_gc=1/1 heap_dump=0/1 thread_dump_to_file=1/0 jfr_start=0/1 allowed=2 blocked=3
```

(`<command>=allowed/blocked`).

## Design notes

- All DCmd `execute()` implementations share the C++ signature
  `void execute(DCmdSource, JavaThread*)`, so a single templated replacement
  dispatches by `CommandIndex`; the X-macro table is the only place that names
  commands, slots, and labels.
- Counter state is per-command atomics only — no locking; safe from any attach
  thread (repo rule 8: hot paths use atomics and `snprintf`/`fprintf(stderr)`
  into stack buffers only).
- All patches are reverted on `VMDeath` and `Agent_OnUnload` via the shared
  `hp::AgentContext` cleanup path.

Verified on: SapMachine 25, aarch64 macOS Sequoia.
Category: 🛡️ Good-karma policy guard
