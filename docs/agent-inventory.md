# Agent inventory — overlap audit and triage (2026-09-23)

44 agent directories (`experiments/` ×28, repo root ×16), excluding the
`hotpatch/` shared library, the `math-live/` demo app, `docs/`, `tests/`.

Method: read every README, checked `make check`/pytest presence, verified
claimed seams against the source where overlap was suspected.

## Categories

- **unfinished** — prototype stubs that don't build/test in CI
- **useful and fun** — keepers: unique seam or unique effect worth demoing
- **not needed** — another agent covers the same job and does it better

## 1. Unfinished (2)

| Agent | Evidence | Recommendation |
|---|---|---|
| `class-loader-spy` | No Makefile; README: "Early prototype — the patch is not yet applied by default"; absent from root `make check` and pytest | Finish or delete; per-instance patching is already demoed by `InstanceVtablePatch` and `thread-hider` |
| `method-call-counter` | ~~No Makefile; ARM64-only asm; absent from `make check`/pytest~~ **Finished in part 4 (2026-09-23): full agent with counting-forwarder stubs, tests, CI** | Kept as a full agent |

## 2. Useful and fun — keep (27)

| Agent | Why keep |
|---|---|
| `allocation-tracker` | Only agent on the G1 fast-allocation seam (`mem_allocate`); size-bucket histogram |
| `attach-audit` | Generic 8-command DCmd audit (X-macro table); the closest thing to a unified DCmd observer |
| `class-init-tracer` | Best of the class-load observation starters; canonical RegisterNatives bridge demo |
| `exception-suppressor` | Broad + dramatic: drops all async exceptions at the handshake choke point |
| `explicit-gc-rate-limiter` | Most realistic policy demo (cooldown window instead of hard block) |
| `gc-toggle` | G1-suppression flagship with a runtime Java API |
| `heap-dump-policy-guard` | Only agent that hard-refuses dump requests |
| `heap-dumper-sanitizer` | Crown jewel: real in-stream sanitization, parallel-dump hardened |
| `heap-watermark-hooks` | Rich watermark→Java-callback API (thresholds, cooldowns) |
| `intrinsic-killer` | Vetoes all C2 intrinsics at `is_intrinsic_supported` |
| `jfr-gz-writer` | dup fd at safepoint-write VM op + background gzip; non-trivial engineering |
| `jfr-start-policy-guard` | Only refuser for `JFR.start` |
| `jfr-throttle-override` | Unique JFR seam (`JfrEventThrottler`) |
| `jit-logger` | Lightweight C2 compile logger; complements jit-suppressor |
| `jit-suppressor` | `set_not_compilable` with runtime Java API |
| `memory-pool-faker` | Unique JMX stat spoof (Eden ÷100); handles ARM64 sret correctly |
| `npe-stub` | Interpreter-level NPE rewrite; repo-documented special case (mode 2 crash demo) |
| `safepoint-logger` | Best VM-op observer: name + duration per safepoint |
| `structured-jvm-log-bridge` | Structured `-Xlog` parsing off `defaultStream::write`, bridged to Java |
| `suspend-immunity` | Unique handshake-guard seam; bestseller evil trick |
| `system-gc-interceptor` | Only `Method*` entry-point surgery demo (`System.gc()`), not a vtable patch |
| `thread-dump-spy` | Only agent that sees thread dumps from **jstack** too (`VM_ThreadDump::doit`) |
| `thread-dump-to-file-guard` | Only refuser for `Thread.dump_to_file` |
| `thread-hider` | Makes a thread invisible to jstack/JMX/JFR |
| `thread-namer` | Pure fun, harmless; guaranteed smile in thread dumps |
| `tty-hijack` | Captures the JVM's global `tty` to a gzip log |
| `vmstructs-probe` | Research utility backing rule 5 (runtime offset discovery); keep as tooling |

## 3. Not needed — another agent covers it better (15)

| Agent | Covered by | Why the coverer is better |
|---|---|---|
| `gc-disabler` | `gc-toggle` | README itself says gc-toggle is the toggleable version; gc-disabler is identical minus API. Note: AGENTS.md rule 6 names it as the documented load-and-forget exception — removal requires an AGENTS.md edit |
| `gc-phase-tracer` | `safepoint-logger` | Patches only 2 G1 doit() slots; safepoint-logger already logs those same ops with durations, generically |
| `vm-operation-logger` | `safepoint-logger` | Same job (log every VM op by name); safepoint-logger adds durations. Name histogram could move over if missed |
| `output-capturer` | `tty-hijack` + `structured-jvm-log-bridge` | Both capture `defaultStream` content with payload; capturer only counts bytes — trivially addable to either |
| `heap-dump-hijack` | `heap-dumper-sanitizer` + `heap-dump-policy-guard` | Writes a fake HPROF to a hardcoded path; the sanitizer produces a real sanitized dump and the guard refuses outright — both better answers |
| `heap-dump-redactor` | `heap-dumper-sanitizer` | Self-described "basic redactor": also writes a placeholder instead of sanitizing. Subsumed |
| `heap-dumper-seam-probe` | `heap-dumper-sanitizer` | Its entire purpose was proving the `VM_HeapDumper::doit` seam the sanitizer now exercises exhaustively (parallel, gz, MXBean, fail-closed) |
| `system-gc-guard` | `explicit-gc-rate-limiter` | Same slot, same dispatch; rate-limiter with `cooldown_ms`≈∞ is the guard. Fold as a `mode=` option |
| `thread-dump-annotator` | `attach-audit` | Identical `ThreadDumpDCmd::execute` seam for source/count audit; attach-audit's table already covers that command. Timing would be a small add there |
| `thread-activity-logger` | `class-init-tracer` | Pure JVMTI THREAD_START/END demo, no JVM-internals hacking at all; class-init-tracer shows the same callback→RegisterNatives pattern |
| `gc-cause-logger` | `class-init-tracer` + any patching agent | Starter bridging JMX MXBeans with zero internals patching; its pedagogy is fully covered |
| `oom-notifier` | — | Starter pedagogy only; equivalent observable via ordinary JVMTI/JMX tooling; nothing depends on it |
| `redefine-watcher` | `class-init-tracer` | Same ClassLoad/ClassPrepare observation loop with a README that documents a constraint instead of a feature; policy docs belong in AGENTS.md |
| `heap-watermark-cmd` | `heap-watermark-hooks` | Verified: both patch the same 7 `doit_epilogue()` vtable slots and read identical used/capacity fields. A shell command is just a hook body; fold as a `Runtime.exec` example into hooks |
| `capacity-monitor` | `heap-watermark-hooks` | One-time curiosity (how often `capacity()` is queried); insight exhausted after one run; hooks reads the same heap geometry meaningfully |

## 4. Overlap clusters worth knowing even among keepers

- **Guard family template**: `heap-dump-policy-guard`, `jfr-start-policy-guard`,
  `thread-dump-to-file-guard` (plus foldable `system-gc-guard`,
  `explicit-gc-rate-limiter`) are one template × 5 DCmd slots.
  `attach-audit`'s X-macro table shows how these could be a single
  `dcmd-policy` agent with per-command `audit|refuse|rate-limit` config.
  Kept individually for demo readability, but this is the cleanest
  codebase-size reduction if wanted.
- **output seam**: `tty-hijack` and `structured-jvm-log-bridge` both hook
  `defaultStream::write`; complementary (byte sink vs structured parse).
- **exception family**: `npe-stub` (interpreter stub) and
  `exception-suppressor` (async handshake) overlap conceptually but attack
  genuinely different seams; keep both.

## Summary

| Category | Count |
|---|---|
| Unfinished | 2 |
| Useful and fun | 27 |
| Not needed | 15 |

Removing the 15 "not needed" agents (+ deciding the 2 prototypes) shrinks the
fleet from 44 → 27–29 agents, with zero loss of demoed capability.

---

## Execution note (2026-09-23)

The prune above was executed in full: the 15 "not needed" agents were deleted
(`git rm -r`). References were scrubbed from the root `Makefile` AGENTS list
(44 → 29 buildable agents), `tests/test_agents.py` (56 → 40 behavioural tests),
`tests/run_tests.sh` (9 harness blocks removed), `.github/workflows/ci.yml`
(10 build/test steps removed), the root `README.md` agent table (11 rows),
`POSSIBILITIES.md` (superseding pointers updated to `attach-audit`,
`explicit-gc-rate-limiter`, `heap-dump-policy-guard`, `safepoint-logger`),
`gc-toggle/README.md` and `system-gc-interceptor/README.md` cross-refs, and
`AGENTS.md` (the `gc-disabler` load-and-forget exception under rule 6 and the
build-only-in-CI note under testing are gone — every remaining agent now
cleans up on `VMDeath` / `Agent_OnUnload` without exceptions).

The prototype dir (`method-call-counter`) was later finished into a full agent
(see "Execution note part 4" below); `class-loader-spy` was deleted in part 3.
The guard → `dcmd-policy` unification and
the `heap-watermark-cmd` → `heap-watermark-hooks` fold kept the hooks-native
command-fire feature as an acknowledged small capability gap (documented in
the fold table above).

---

## Audit executed — part 2: guard-family fold (2026-09-22)

The dcmd guard family (`heap-dump-policy-guard`, `thread-dump-to-file-guard`,
`jfr-start-policy-guard`, `explicit-gc-rate-limiter`) has been collapsed into a
single unified agent: **`experiments/dcmd-policy/`**.

- One X-macro command table over 6 DCmds (`system_gc`, `heap_dump`,
  `thread_dump`, `thread_dump_to_file`, `jfr_start`, `jfr_dump`).
- Per-command policies via agent options: `allow`, `audit`, `refuse`,
  `rate-limit:<ms>` — e.g.
  `system_gc=rate-limit:60000,heap_dump=refuse`.
- Only configured commands are patched (least invasive by default).
- Per-command `allowed`/`blocked` atomic counters, exposed to Java via a
  native `policySummary()`; all patches reverted on VMDeath/
  `Agent_OnUnload`.

Repo is now 26 agent dirs. `make check` and `pytest tests/test_agents.py`
green after the fold.

`attach-audit` stays as the observation-only specialist (source attribution +
VM.record leak stats), `dcmd-policy` is the enforcement arm of the same attach
surface.

---

## Re-audit — part 3: the current 26 (2026-09-23, post dcmd-policy fold)

Method: for every agent, checked whether another remaining agent covers the
same job better, then assigned one category: **unfinished** /
**useful and fun** / **not needed**.

### 3.1 Unfinished (2)

| Agent | State | Recommendation |
|---|---|---|
| `class-loader-spy` | No Makefile, patch not applied by default, absent from CI. Per-instance vtable patching is already demoed by `thread-hider` and by `hp::InstanceVtablePatch` itself | **Cut** — finishing it would produce a duplicate demo |
| `method-call-counter` | ~~No Makefile; ARM64 inline-trampoline infra in place but no target wiring; absent from CI~~ **Finished in part 4 — full agent (see below)** | **Keep** — the concern about "a counting demo dcmd-policy shows structurally" was wrong: per-method `_i2i_entry` forwarders count *Java-level* method invocations, which dcmd-policy's dcmd seam cannot see |

### 3.2 Not needed — covered better elsewhere (1)

| Agent | Covered by | Why the coverer is better |
|---|---|---|
| `attach-audit` | `dcmd-policy` | After part 2, `dcmd-policy` covers the **same 8 DCmds** (GC.run, GC.heap_dump, Thread.print, Thread.dump_to_file, JFR.start, JFR.configure, JFR.dump, JFR.stop). Its `audit` mode logs before/after with source attribution — attach-audit's entire feature set. Remaining deltas are small: by-source aggregate counters and the native summary shape. Close the gap in `dcmd-policy` (add by-source counters), then cut |

### 3.3 Useful and fun (23) — keep

| Agent | Why it earns its seat |
|---|---|
| `gc-toggle` | Flagship: G1 suppression with a runtime Java toggle API |
| `thread-hider` | Canonical `InstanceVtablePatch` demo; thread invisible to jstack/JMX/JFR |
| `thread-namer` | Pure fun; guaranteed smile in thread dumps |
| `tty-hijack` | Simplest truthful `defaultStream::write` demo (raw capture → gzip) |
| `npe-stub` | Interpreter-level NPE rewrite; documented crash-demo special case |
| `safepoint-logger` | Best VM-op observer: name + duration per safepoint |
| `jit-suppressor` | `set_not_compilable` + runtime Java API |
| `heap-watermark-hooks` | Rich watermark → Java callback API (thresholds, cooldowns) |
| `allocation-tracker` | Only agent on the G1 fast-allocation seam (`mem_allocate`) |
| `suspend-immunity` | Unique handshake-guard seam (`SuspendThreadHandshake::do_thread`); bestseller evil trick |
| `intrinsic-killer` | Vetoes all C2 intrinsics at `is_intrinsic_supported` |
| `exception-suppressor` | Drops all async exceptions at the handshake choke point |
| `jit-logger` | Observation-only complement of jit-suppressor (`C2Compiler::compile_method`); different effect, tiny agent |
| `thread-dump-spy` | Only agent that sees thread dumps from **jstack** (`VM_ThreadDump::doit`), not just the dcmd — dcmd-policy's `thread_dump` rows do not cover jstack |
| `jfr-throttle-override` | Unique `JfrEventThrottler` seam |
| `memory-pool-faker` | Unique JMX stat spoof (Eden ÷100), ARM64 sret handled correctly |
| `system-gc-interceptor` | Java-level `System.gc()` via `Method*` entry surgery — the bookend to dcmd-policy's operator-level `system_gc` row; neither covers the other |
| `dcmd-policy` | Unified policy/enforcement arm for the whole attach surface (8 commands × 4 policies) |
| `class-init-tracer` | Canonical JVMTI observation + RegisterNatives bridge demo |
| `vmstructs-probe` | Tooling behind repo rule 5 (runtime offset discovery) |
| `structured-jvm-log-bridge` | Structured `-Xlog` parse off the defaultStream seam + Java bridge |
| `heap-dumper-sanitizer` | Crown jewel: in-stream HPROF sanitization, parallel-dump hardened |
| `jfr-gz-writer` | dup-fd at the safepoint-write VM op + background gzip |

### 3.4 Known seam-sharers inside "useful and fun" (kept, complementary)

| Pair | Shared seam | Different effect |
|---|---|---|
| `tty-hijack` ↔ `structured-jvm-log-bridge` | `defaultStream::write` | raw byte capture+gzip vs structured `-Xlog` parse + Java bridge |
| `jit-logger` ↔ `jit-suppressor` | C2 compile pipeline | log-every-compile vs mark-non-compilable |
| `dcmd-policy` ↔ `system-gc-interceptor` | explicit-GC policy | operator-facing dcmd vs Java-level `System.gc()` |

### 3.5 Summary

| Category | Count | Action |
|---|---|---|
| Unfinished | 2 | cut both (decision) |
| Not needed | 1 | close the by-source-counter gap in `dcmd-policy`, then cut `attach-audit` |
| Useful and fun | 23 | keep |

Executing the above takes the fleet from 26 → 23 agent dirs, with no loss of
demoed capability (one capability gap to close first: per-source counters in
`dcmd-policy`).

---

## Execution note part 3 (2026-09-23)

Executed per decision: **attach-audit and class-loader-spy removed.**
`method-call-counter` stays as the one acknowledged unfinished prototype
(shelved, not built). Before cutting attach-audit, its one distinguishing
capability — the per-source aggregate histogram (attach / mbean / internal /
other) — was added to dcmd-policy (`src_*` fields in `policySummary()` and
the VMDeath stderr line), so the cut is capability-neutral. References
scrubbed: root `Makefile` AGENTS list, `tests/test_agents.py` (behavioural
test + parametrize build list), `tests/run_tests.sh` harness block, root
`README.md` table row, `POSSIBILITIES.md` cross-refs (re-pointed to
dcmd-policy). Fleet: 26 → 24 agent dirs (+ hotpatch lib + math-live demo).

---

## Execution note part 4 (2026-09-23): method-call-counter finished

The last unfinished prototype is now a full agent. Design pivot vs. the old
prototype draft: no template-code patching (the old idea — overwrite the first
instructions of the generated interpreter entry — would have corrupted shared
VM-generated code and need instruction relocation). Instead, the same
payload (atomic counter bump + tail call) is delivered to a *per-method stub*
owning a private JIT page address, via `Method*` surgery on
`_from_interpreted_entry` **and** `_i2i_entry` (invoke* handlers read the
former, JIT c2i adapters read the latter — on SapMachine 25 aarch64 both hold
the same generic entry address, so the stub forwards to that one original).

Key findings recorded in the agent README / header comments:

- `_from_interpreted_entry == _i2i_entry` for normal methods on SapMachine 25
  aarch64; single-slot patching of `_i2i_entry` alone intercepts nothing for
  interpreted callers (verified empirically: counters stayed 0).
- The forwarder stub clobbers only `x16/x17` (`rscratch1/2`, dead at every
  call boundary) and uses ARMv8.1 LSE `stadd` — no locks, no allocation, fully
  sanction-compliant for hot paths (AGENTS.md rule 8).
- `Method::set_not_compilable` on targets keeps counting exact past compile
  thresholds (compiled callers still reach the stub via c2i adapters); the NC
  flag bits are reverted with the rest of the patch on VMDeath/OnUnload.

Wired into root `Makefile` AGENTS, `make check`, `tests/test_agents.py`
(build list + behavioural test with exact-count assertions), `tests/run_tests.sh`,
root `README.md` table. The `TIDY_EXCLUDE` carve-out (naked asm prototype)
is gone — the finished agent is plain C++17 with verified instruction encodings.

Fleet: 24 → 24 agent dirs; the prototype slot in "Unfinished" is now empty.

---

## Audit part 5 (2026-09-23): post-growth re-triage — "is anything else redundant?"

Fleet: 24 agent dirs (+ `hotpatch/` lib, + `math-live/` demo app, both exempt
from triage). Method same as before: every seam re-checked against the current
README tables and sources; the question asked was sharper than before —
*does another agent now cover this one and do it better?*

### 5.1 Unfinished (0)

The category is empty for the first time: `method-call-counter` was finished
(part 4), `class-loader-spy` was cut (part 3).

### 5.2 Not needed — another agent covers it better (1 cut + 2 borderline)

| Agent | Covered by | Why cut |
|---|---|---|
| `class-init-tracer` | `method-call-counter` + `vmstructs-probe` | It is the last "pure JVMTI starter" — the same species part 2 cut as `thread-activity-logger`/`gc-cause-logger`/`oom-notifier`/`redefine-watcher` (no internals hacking; redefine-watcher was cut for duplicating its own ClassLoad/ClassPrepare loop). Its two differentiators are now absorbed: (a) canonical `ClassPrepare`→`RegisterNatives`→Java-summary bridge — superseded by `method-call-counter`, which does the identical bridge and is richer and CI-tested; (b) the gentle no-patching observation slot — filled by `vmstructs-probe`. Recommend **cut** (loss: loaded/prepared class counters, pure JVMTI boilerplate that part 2's precedent deemed non-qualifying) |
| `thread-namer` (borderline, kept) | `thread-hider` | Same single-slot `InstanceVtablePatch` technique 1:1. Kept only for the unique residual insight (jstack reads C++ `JavaThread::name()` while `Thread.getName()` reads the Java field) + the guaranteed smile. If trimming further: fold the insight into thread-hider's README and cut |
| `structured-jvm-log-bridge` (borderline, kept) | `tty-hijack` (JFR mode) | Both parse structure out of `defaultStream::write`; tty-hijack's JFR variant ships level/area/message as queryable JFR events. Bridge's unique residual: records return *in-process into Java* via callback. Kept as a seam-sharing pair (5.3) |

### 5.3 Useful and fun (21 hard keeps + 2 borderline keeps)

(verified no better coverer exists for each)

| Agent | Why it earns its seat |
|---|---|
| `gc-toggle` | G1-suppression flagship; runtime Java toggle API; unique heap-vptr-copy technique |
| `thread-hider` | Canonical `InstanceVtablePatch` demo; thread invisible to jstack/JMX/JFR |
| `thread-namer` | *(borderline — see 5.2)* name-vs-field gap insight; pure fun |
| `tty-hijack` | `defaultStream::write` → gzip, plus the JFR `TtyLog` variant mode |
| `npe-stub` | Only interpreter-stub swap demo; documented crash-demo special case |
| `safepoint-logger` | Global VM-op observer (every safepoint name+duration); no other agent covers the whole VM-op set |
| `jit-suppressor` | `set_not_compilable` + runtime Java API; now load-bearing pattern for method-call-counter |
| `heap-watermark-hooks` | VM_GC epilogue → Java callback API (thresholds, cooldowns); 28-slot cross-GC coverage |
| `allocation-tracker` | Sole `mem_allocate` seam; allocation size histogram |
| `method-call-counter` | per-method exact call counting past JIT thresholds; unique counting-forwarder technique |
| `suspend-immunity` | `SuspendThreadHandshake` drop; bestseller evil trick |
| `exception-suppressor` | `AsyncExceptionHandshake` drop — opposite pedagogy of suspend-immunity, different handshake class |
| `intrinsic-killer` | Sole `C2Compiler::is_intrinsic_supported` veto |
| `jit-logger` | Sole `C2Compiler::compile_method` observer (smart complement to jit-suppressor: log vs freeze) |
| `thread-dump-spy` | Sees `VM_ThreadDump` from jstack/JVM-TI too — dcmd-policy's rows only see the dcmd path |
| `jfr-throttle-override` | Sole `JfrEventThrottler` seam |
| `jfr-gz-writer` | dup-chunk-fd at safepoint write + background gzip |
| `memory-pool-faker` | Sole JMX stat spoof (Eden ÷100) |
| `system-gc-interceptor` | Blocks Java-level `System.gc()`/`Runtime.gc()` — counting forwarder (method-call-counter) cannot block, dcmd-policy cannot see Java-level callers; unique effect |
| `dcmd-policy` | Unified operator-surface policy (8 dcmds × allow/audit/refuse/rate-limit) |
| `structured-jvm-log-bridge` | *(borderline — see 5.2)* in-process Java bridge for `_tty` records |
| `vmstructs-probe` | Tooling behind repo rule 5 (runtime offset discovery) |
| `heap-dumper-sanitizer` | Crown jewel: in-stream HPROF redaction, parallel-dump hardened |

### 5.4 Summary

| Category | Count | Agents |
|---|---|---|
| Unfinished | 0 | — |
| Not needed (cut recommended) | 1 | class-init-tracer |
| Borderline (cut only under heavier pressure) | 2 | thread-namer, structured-jvm-log-bridge |
| Useful and fun | 21 | everything else |

Executing the one clean cut takes the fleet to 23 agent dirs. Doc fix applied in
the same pass: `allocation-tracker` had no row in the root README table (now added).

---

## Execution note part 5 (2026-09-23): class-init-tracer cut

Executed per the 5.2 recommendation: `experiments/class-init-tracer` deleted
(`git rm -r`). The RegisterNatives→Java bridge pattern it was kept to
demonstrate remains fully exercised by `method-call-counter` (and five other
agents `RegisterNatives`-back agent APIs); loaded/prepared class counters were
anchored as pure-JVMTI boilerplate, matching the part-2 precedent that cut its
four sibling starters.

References scrubbed: root `Makefile` AGENTS list, `tests/test_agents.py`
(build list + behavioural test), `tests/run_tests.sh` harness block, root
`README.md` table row. The historical plan doc
(`docs/superpowers/plans/2026-09-16-hotpatch-refactor.md`) retains its
references, consistent with parts 2/3 (it also references other long-deleted
agents and is a snapshot, not documentation of current state).

Fleet: 24 → 23 agent dirs (+ hotpatch lib + math-live demo). Verified after
the cut: root `make check` all PASS (25 targets = 23 agents + hotpatch +
root), pytest green.

## Part 6 — Fleet-wide verification pass (2026-09-23) — execution note

Triggered by a request to "test every agent properly and check that it is
safe and works". Method: clean rebuild, format + tidy, root `make check`,
pytest, `run_tests.sh`, a per-agent rule-6/rule-8 source audit, and 3× repeat
runs of the affected demos. Findings (all fixed):

1. **allocation-tracker demo was vacuous.** Patching only
   `G1CollectedHeap::mem_allocate` (the slow path) counted *zero* for the
   1000×8KB small-object demo — all churn stayed in thread-local TLAB
   refills, so `total allocations: 0` and the old `make test` grep checks
   passed regardless. Fix: dual-patch `mem_allocate` **and**
   `allocate_new_tlab` (fast-path TLAB refill), humongous arrays (4×4MB)
   added to Demo.java to force the slow path, and both Makefile and pytest
   now grep for `[1-9]` (non-zero) counters on each path. Post-fix run:
   slow-path 4 allocs / 16,777,280 B, TLAB refills 11 / ~10.4 MB.
2. **Three agents lacked a VMDeath callback** (rule 6): allocation-tracker
   and heap-watermark-hooks relied on `Agent_OnUnload` alone. Both now
   register VMDeath and share one idempotent cleanup path
   (`Agent_OnUnload` calls the same guarded function, as in
   exception-suppressor). vmstructs-probe is exempt — it installs no patches.
3. **`tests/run_tests.sh` had two stale expectations**, failing on HEAD
   before any of these edits (12/14): the hotpatch block expected
   `slot descriptors OK` (no longer printed; now asserts ctest's
   `100% tests passed`), and the heap-dumper-sanitizer block expected
   `HEAP-DUMPER-SANITIZER calls=` (now `zeroedArrays=`). After the fix:
   14/14 pass.
4. **Stability**: allocation-tracker / heap-watermark-hooks `make test` pass
   3/3 consecutive runs each.
5. **Known environment soft-warning (pre-existing, non-fatal)**:
   jfr-gz-writer logs `vm_protect(RWX) failed` when hooking
   `JfrChunkWriter::close` on this machine; its safepoint-write hook covers
   the case and the demo still verifies gz validity. Left as-is; the README
   documents the fallback.

Post-pass state: `make format-check` ✓, `make tidy` ✓, root `make check`
25/25 ✓, pytest 57/57 ✓, `run_tests.sh` 14/14 ✓.

## Hardening pass (round 2) — deep verification of every agent

A second, deeper pass: every agent re-exercised, marker-grep tests upgraded to
behavioural tests, ~25 new pytest cases, five vacuous Makefile `check` chains
replaced with real assertions, and one genuine functional bug fixed.

**Genuine bug fixed: gc-toggle could never re-enable GC.** Every replacement
(`collect`, `do_full_collection`, all `VM_G1*::doit` hooks) swallowed the call
unconditionally — the `g_gc_disabled` flag only decided whether to *log*, never
to *forward*. `enable()` flipped the flag but the hooks kept dropping GCs
forever; the demo printed "Done. GC ran successfully." vacuously (proven by
loading the agent, never disabling, and watching `System.gc()` produce no
pause). Fix: every hook now captures its original entry (VtablePatch::orig /
InstanceVtablePatch::orig_vtable) and forwards when GC is enabled; each op has
its own hook (a shared hook cannot know which original to call). The demo now
self-verifies via new agent-side natives `suppressedCount()`/`forwardedCount()`
(JMX MXBeans proved unusable here — initialising the management layer inside the
no-GC window destabilises the expansion path and uncaught-OOMs the demo): it
fails if anything is forwarded while disabled, if nothing was suppressed, or if
`System.gc()` is still swallowed after `enable()`. Post-fix evidence: 287
suppressed / 0 forwarded while disabled, 2 forwarded after re-enable, and a real
`Pause Full (System.gc()) 603M->1M(64M)` in `-Xlog:gc`.

**New pytest hardening suite (~25 cases, 82 total):**

- `test_every_patch_agent_reverts_on_vmdeath` — parametrized over all 20
  dispatch-patching agents: `make test` must exit 0 AND print a non-zero VMDeath
  revert marker (fleet-wide runtime proof of rule 6; vmstructs-probe exempt —
  no patches; jit-suppressor exempt — bits only, separate test; npe-stub mode 2
  exempt — crash demo).
- gc-toggle: ordering + zero-GC-while-disabled via `-Xlog:gc*` sections.
- tty-hijack: gz-file test rewritten — `java -version` ran too early and the old
  test passed on pre-existing stale gz files; now runs the Test workload in a
  fresh tmp cwd, gunzips the result, and asserts real compiler output inside
  (plus the VMDeath revert marker, since the quiet `make test` hides it).
- exception-suppressor: negative baseline — injector-only run must exit
  non-zero with DEMO-FAIL (proves the positive test isn't vacuous); positive
  test now also asserts all 5 injections suppressed + revert.
- allocation-tracker: `=quiet` suppresses all agent lines; non-G1 (SerialGC)
  run must not crash the JVM.
- thread-namer: ≥4 distinct adjective-noun names.
- memory-pool-faker: value-level — JMX-observed committed == real/100 (±1 KiB).
- safepoint-logger: ≥3 well-formed `[safepoint] <op> <ms> thread=...` lines.
- structured-jvm-log-bridge: seen/emitted/dropped counter consistency.
- npe-stub mode 0: loads gracefully (patch applied OR cleanly disabled) and the
  app always reaches its catch block.
- jit-suppressor: non-zero "N method(s) marked not-compilable" at VMDeath.

**Agent changes enabling observability:** thread-namer VMDeath now logs
"N instance vtable(s) restored" (it reverted silently before); jit-suppressor
logs its suppression count at shutdown; tty-hijack uninstall logs an explicit
"patch reverted on VMDeath" (this also feeds the revert sweep).

**Vacuous `check` chains strengthened** (were `check: test` + unconditional
`echo PASS`): jit-suppressor, npe-stub (now assert patch/graceful-disable +
Caught), thread-hider (hide→restore sequence + revert marker), safepoint-logger
(≥3 lines + revert + done), tty-hijack (fresh gz must exist, be non-empty,
contain compile lines). Existing strong checks (method-call-counter,
system-gc-interceptor, dcmd-policy, experiments/* with grep chains) unchanged.
One vacuous-check lesson repeated: a green `make check` means nothing unless it
greps for *behavioural* output, not just demo exit 0.

**Misc resilience:** gc-toggle probes `__ZTV18VM_G1PauseRemark` /
`__ZTV19VM_G1PauseCleanup` presence first — their vtables are dead-stripped in
this libjvm build, and probing avoids scary-but-harmless find_vtable_slot ERR
lines (logs an INFO "degraded" instead; concurrent-mark suppression still
covered by `VM_G1TryInitiateConcMark`). tty-hijack `make clean` now removes
hs_err/*.jfr strays; repo deloused of pre-existing stray artifacts.

## Hardening pass (round 3) — fleet audit, bug fixes, build hygiene

A full-fleet audit (all 23 agents + hotpatch.h), driven in part by two parallel
line-by-line sub-reviews, turned up nine confirmable defects, all fixed with
regression tests or improved checks:

**Functional bugs fixed:**

- **gc-toggle overflow starvation** — when suppression was active and the
  fallback `attempt_allocation_at_safepoint` returned null (heap full or
  symbols unresolved), the hook wrote `_result=null` and moved on: the JVM
  would OOM *without ever running a real GC*. Hooks now forward to the real
  `VM_G1CollectForAllocation::doit()` in that case. New `GcToggleOverflow`
  demo (96 MB heap, allocate-until-OOM while suppressed) asserts
  `suppressed>0, forwarded>0, oom caught`; covered by `make check` greps and
  `test_gc_toggle_overflow_falls_back_to_real_gc`.
- **jfr-gz-writer chunk rotation** — enqueue deduped on `cw_fd_ptr`, which the
  JVM *reuses* across rotated chunks → chunk N+1 silently dropped after chunk N;
  dedup is now keyed on the unique chunk path. And `output=<fixed>` produced
  the same path for every chunk → rotations truncated earlier chunks; later
  chunks now get `.partNNN.gz/.zst` suffixes (first chunk keeps the requested
  name exactly, so single-chunk flows and validate.py are untouched).
- **jfr-gz-writer I/O completeness** — `read_fd`/`write_file` used single
  read()/write() syscalls for GB-scale payloads; both now loop with EINTR
  retry.
- **tty-hijack-ws remote DoS** — `substr(colon + 2)` on a bare `Key:` header
  threw `std::out_of_range`; uncaught on the HTTP handler thread that means
  `std::terminate` → the whole JVM aborts for any client. The parser now skips
  optional whitespace defensively; covered by
  `test_tty_hijack_ws_malformed_headers_do_not_crash_jvm` (sends garbage and
  proves the server still answers afterwards).
- **tty-hijack-jfr / structured-jvm-log-bridge OOB read** — the
  `std::string(str ? str : "", len)` idiom reads `len` bytes from a 1-byte
  literal when `str==nullptr` with `len>0`; both sites now construct the raw
  copy only from real bytes.
- **dcmd-policy / heap-dumper-sanitizer orphaned patches** — a mid-loop patch
  failure made `Agent_OnLoad` return `JNI_ERR` *after* earlier patches were
  already live; since JVMs never fire VMDeath for an agent that failed to
  load, the JVM kept running modified with no cleanup path (heap-dumper:
  `replacement_execute` would even fire with a null original). Both now call
  `g_ctx.shutdown()` on partial failure.
- **vmstructs-probe robustness** — `write(2)` used `snprintf`'s would-be length
  (over-read on a corrupt VMStructs table); stride/entries are now validated
  (`stride==0` was an infinite loop) and the scan is hard-capped.
- **Makefile dep hygiene** — most dylib rules didn't list `hotpatch.h`, so a
  shared-header edit left stale agents that *pass* their checks against old
  headers. Every rule now depends on `$(HOTPATCH_H)` (+ local `slots.h` where
  present); `common.mk` defines it. Agents without explicit patch targets
  (thread-namer) gained a checked `GetEnv`/`GetThreadInfo` and a real
  Agent_OnUnload cleanup path.

**Rule-8 (async-safety) sweep:**

- exception-suppressor and thread-dump-spy printed via `HP_INFO`/`fprintf`
  inside hook code that runs at safepoints/handshakes — a stopped Java thread
  holding the stdio lock could deadlock the VM. exception-suppressor now only
  bumps a counter; thread-dump-spy switched to stack-buffer `snprintf` + bare
  `write()` (the safepoint-logger idiom).
- tty-hijack's `LogBuffer` grew via `realloc` inside the tty hot path, taking
  the heap lock behind the VM's back; the buffer is now fixed-capacity (1 MB)
  and overflow is dropped and counted.
- All probe-for-optional symbols (`_JVM_GC`/`JVM_GC` alternates, jit's `tty`
  manglings, suspend-immunity vtable candidates, gc-toggle's PauseRemark/
  Cleanup vtables) use the new `hp::find_symbol_quiet()` — expected absence is
  silent, so real `find_symbol` ERR lines mean something again.

**Identity/cleanup unification:**

- Fleet-wide: VMDeath paths that called `AgentContext::revert_all()` now call
  the documented `shutdown()` (revert + disarm the CRT-teardown destructor),
  and `revert_all()` no longer prints noise on the empty second call.
- The VMDeath + Agent_OnUnload double-cleanup printed every agent's summary
  line twice; a one-shot `g_cleaned` CAS guard now dedupes cleanup
  (exception-suppressor, thread-dump-spy, gc-toggle, jit-suppressor,
  thread-namer, tty-hijack, intrinsic-killer, jfr-throttle-override,
  jit-logger, memory-pool-faker).
- Standalone static `InstanceVtablePatch` objects (structured-jvm-log-bridge,
  tty-hijack) use `shutdown()` rather than `revert()` so their destructors
  can't run into a dead patch-registry mutex at CRT teardown.

**Tests:** +2 pytest cases (overflow fallback, malformed-header WS
survival) and strengthened make-side greps (gc-toggle check now asserts smoke
+ overflow behaviour; vmstructs-probe asserts a non-zero match count and
well-formed `VMSTRUCT` lines). Orphaned artifacts from the removed
class-init-tracer experiment and assorted `.jfr`/`hs_err` debris pruned.

