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
| `system_gc` | `GC.run` | `SystemGCDCmd::execute` (slot 2 by descriptor) |
| `heap_dump` | `GC.heap_dump` | `HeapDumpDCmd::execute` |
| `thread_dump` | `Thread.print` | `ThreadDumpDCmd::execute` |
| `thread_dump_to_file` | `Thread.dump_to_file` | `ThreadDumpToFileDCmd::execute` |
| `jfr_start` | `JFR.start` | `JfrDCmd::execute` (inherited) |
| `jfr_stop` | `JFR.stop` | `JfrDCmd::execute` (inherited) |
| `jfr_dump` | `JFR.dump` | `JfrDCmd::execute` (inherited) |
| `jfr_configure` | `JFR.configure` | `JfrConfigureFlightRecorderDCmd::execute` (own override) |

Policies:

| Policy | Effect |
|---|---|
| `allow` | forward, count only |
| `audit` | forward, count, log `before`/`after` with request source (AttachAPI / MBean / Internal) |
| `refuse` | count + log, never forward — no side effects; jcmd still gets a reply |
| `rate-limit[:<ms>]` | at most one execution per window (default 60000 ms); repeats refused |

Parsing is strict: a typo like `refuse2` or an unknown command name is
reported on stderr and **ignored** (fail-safe: never silently enforce or
silently disable).

**Commands not mentioned in the options are left completely untouched** — their
vtable slots are not even patched.

Production-paranoid profile:

```
-agentpath:libdcmd_policy=system_gc=rate-limit:60000,heap_dump=refuse,thread_dump_to_file=audit,jfr_start=refuse,jfr_dump=rate-limit:60000,jfr_configure=audit
```

## Demo

`make test` runs two JVMs, each with its own policy set; both must print
`DEMO-PASS` and are verified through native counter assertions:

**Scenario main** = `system_gc=rate-limit:2000,heap_dump=refuse,jfr_start=refuse,thread_dump_to_file=audit`

- two rapid `jcmd GC.run` → one allowed, one blocked; a third call after the
  2 s window expires is **allowed again**, proving window expiry:
  `system_gc=2/1`
- `jcmd GC.heap_dump file.hprof` → refused, no HPROF file (`heap_dump=0/1`)
- `jcmd JFR.start` → refused (`jfr_start=0/1`)
- `jcmd Thread.dump_to_file f.txt` → audited, forwarded, file written
  (`thread_dump_to_file=1/0`)
- totals: `allowed=3 blocked=3`

**Scenario jfr** = `thread_dump=refuse,jfr_start=rate-limit:60000`

- `jcmd Thread.print` x2 → refused (`thread_dump=0/(2+N)`)
- first `jcmd JFR.start` → allowed (recording verified via `JFR.check`),
  repeat inside the window → blocked (`jfr_start=1/1`)
- unconfigured `jcmd JFR.stop` flows through untracked

## Design notes

- All DCmd `execute()` implementations share the C++ signature
  `void execute(DCmdSource, JavaThread*)`, so a single template
  (`replacement_command<CommandIndex>`) is instantiated once per command and
  funnels into `policy_dispatch()`; the X-macro table is the only place that
  names commands, config keys, dcmd labels and slots.
- If any configured slot fails to patch, the already-applied patches are
  rolled back and `Agent_OnLoad` fails (VM startup is refused).
- **Policies also govern internal dcmd callers.** JFR recordings with the
  `default` settings issue `Thread.print` with `DCmdSource=Internal` for the
  periodic `jdk.ThreadDump` event — a `thread_dump=refuse` policy blocks those
  too (see scenario jfr counters). Policy scope is "any `execute()` of a
  configured dcmd, regardless of source"; audit log lines carry the
  `source=` field for attribution.
- Counter state is per-command atomics only — no locking; safe from any attach
  thread. `execute()` runs on the attach-listener / MBean / JFR caller thread
  with no VM lock held, so the hook's `fprintf` audit lines do not violate
  rule 8.
- Final counters are printed on stderr during VMDeath, and all patches are
  reverted on `VMDeath` / `Agent_OnUnload` via the shared `hp::AgentContext`
  cleanup path.
- A per-source histogram (`src_attach` / `src_mbean` / `src_internal` /
  `src_other`, appended to `policySummary()` and the VMDeath line) preserves
  the observability that the removed `attach-audit` agent used to provide —
  this agent is now both halves of observe-and-enforce for the attach surface.

Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
Category: 🛡️ Good-karma policy guard
