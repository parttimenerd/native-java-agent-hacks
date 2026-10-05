# CAUGHT_BUGS

## 2026-09-26 (round 15) — dcmd-policy: a negative rate-limit window silently wrapped to ~584 million years

Found while expanding the test suite (the round-14 per-agent split) to cover option-parser edge cases.

- **File:** `experiments/dcmd-policy/dcmd_policy.cpp`
- **Repro:** `java -agentpath:libdcmd_policy.dylib=system_gc=rate-limit:-5 -version`
- **Observed (pre-fix):** the agent accepted the option and logged `policy=rate-limit window_ms=18446744073709551611` — the "strict, typo-proof" parser let a negative window through as a huge positive one.
- **Root cause:** `strtoull("-5", …)` parses the sign and wraps modulo 2⁶⁴, yielding a non-zero value with a clean `end` pointer — so it passed all three existing guards (`end == num`, `*end != '\0'`, `v == 0`).
- **Fix:** reject a leading `-` before calling `strtoull`; the command is now reported as an invalid rate-limit window and not enforced. (The guard is ordered so the `*end` dereference is short-circuited whenever `strtoull` was skipped.)
- **Validation:** `tests/agents/test_dcmd_policy.py` gained 8 no-crash parser edge cases (typos like `refuse2`/`audi`, empty value, `rate-limit:-5`, `rate-limit:0`, `rate-limit:12x`, unknown command name, a 300-char oversized token) plus 3 strictness-reporting assertions; all pass post-fix, and `rate-limit:-5` now logs `invalid rate-limit window … ignoring command`.

### Round-15 suite-wide edge-case expansion (no new bugs, robustness confirmed)

Beyond the dcmd-policy fix above, the same sweep added behavioral edge-case coverage across every option-reading and dispatch-patching agent. All passed against current sources (no further bugs surfaced):

- **Universal contracts** (`tests/agents/test_revert.py`, `test_bogus_options.py`): double-load ×18 (second `Agent_OnLoad` must chain rc 0 or refuse rc 1, never crash), bare `-version` load-marker ×10, optionless agents surviving bogus option strings ×15. Added a shared `conftest.assert_no_crash` (rc ∈ {0,1}, no `hs_err`/fatal) to keep the assertions readable.
- **method-call-counter**: malformed `method=` targets (`NoDot`, `.m`, `C.`, empty) are reported and skipped; the 17th `method=` past the 16-slot cap is refused with an explicit log line.
- **thread-namer / thread-hider**: a targeted name (`=main`) scopes the patch to that thread; a non-matching name patches nothing without crashing.
- **jfr-gz-writer**: `compress=bogus` and `level=abc/-3/999` (atoi-fed) are tolerated.
- **vmstructs-probe**: no-match filter, empty filter (falls back to default), and >16-token truncation all resolve cleanly.
- **Readability:** applied the existing `conftest.stop()` helper to the duplicated `terminate/communicate/TimeoutExpired/kill` proc-cleanup blocks in `test_math_live.py` and `test_tty_hijack.py`.

### Round-16 cross-agent interaction contract (documented limitation, now pinned)

`tests/agents/test_agent_interactions.py` pins the behaviour when two agents contest the **same** vtable slot. `heap-dumper-sanitizer` and `dcmd-policy` both patch `HeapDumpDCmd::execute`; `hp::find_vtable_slot` locates a slot by scanning the vtable for the target method's function pointer, so once one agent has swapped that pointer for its replacement the other agent can no longer find the slot. This is a documented, deliberate limitation (heap-dumper-sanitizer README: a second loader "cannot find its vtable slots (the first already patched them)"). The robust contract, verified for **both** load orders: the second loader refuses cleanly (`Agent_OnLoad` → JNI_ERR → exit 1, no crash, no hang) while the first agent survives; disjoint agents (dcmd-policy + method-call-counter) coexist and the JVM runs to completion. No code change — the behaviour was already correct, it just had no test.

### Round-17 tty-hijack graceful-degradation error paths (no new bugs)

The tty-hijack base agent takes `logdir=<path>`; the capture is flushed at VMDeath via `gzopen()`. Two error paths had no test:

- **`logdir=` nonexistent directory** — `gzopen` fails with ENOENT; the agent logs `gzopen(...) failed` and the JVM shuts down normally (rc 0). Added `test_tty_hijack_logdir_nonexistent_degrades_cleanly`, and the same contract for the ws variant (`test_tty_hijack_ws_logdir_nonexistent_degrades_cleanly`, asserted as no-crash since the sleeper is SIGTERM-stopped).
- **Over-long `logdir=` (> 1024-byte buffer)** — `strncpy` truncates to a path longer than NAME_MAX, `gzopen` fails with ENAMETOOLONG, no buffer overflow, JVM exits cleanly. Added `test_tty_hijack_logdir_oversized_path_truncates_safely`.

All three passed against current sources. Also applied `conftest.stop()` to the last raw `terminate/communicate/TimeoutExpired/kill` loop in `test_tty_hijack.py` (the two-JVM port-conflict cleanup).

### Round-18 format-violation fix (jit-suppressor)

`jit-suppressor/jit_suppressor.cpp:136` wrapped a `auto* flags = reinterpret_cast<...>` declaration that clang-format wants on a single line (it fits within the column limit). Collapsed it. Verified: `make format-check` → PASS (56 files), `make tidy` → PASS (40 TUs), agent rebuilds and runs (suppresses, exits 0), and the full agent suite stays green. This was the only clang-format non-conformant file among all modified sources — a targeted one-line fix rather than a broad `make format`, to avoid touching unrelated in-flight work.

## 2026-09-26 (round 12) — heap-dumper-sanitizer: mid-dump I/O failure leaked the session claim forever (next dumps refused or cross-completed) → FileWriter-dtor finalize of last resort; TOCTOU fd-binding in post-dump finalize; plus two shared-infra fixes (NativeRegistrar exception leak, stale-header rebuilds)

Full adversarial robustness sweep, concentrated this round on heap-dumper-sanitizer with three parallel streams (GC matrix/memory pressure; sessions/concurrency/lifecycle/signals; parser edges/adversarial files/TOCTOU), plus follow-through of round-12 teammate findings on other agents.

### Bug 1 (HIGH): a dump that fails mid-write poisons all later dumps for the JVM's lifetime

- **File:** `experiments/heap-dumper-sanitizer/heap_dumper_sanitizer.cpp`
- **Repro (deterministic):** 8 MiB RAM disk (`hdiutil attach ram://16384` + HFS), then `jmap -dump:live,file=<ramdisk>/d1.hprof <pid>` against `java -XX:-UseCompressedOops -agentpath:libheap_dumper_sanitizer.dylib MultiType`. The dump fails with ENOSPC mid-write. Then `jmap -dump:live,file=<good>/d2.hprof <pid>`.
- **Observed (pre-fix):** dump 2 is refused by the agent ("another heap dump session is still completing its file merge"), the JVM still creates a 9-byte stub (end record only) and reports `Heap dump file created [9 bytes]`; dump 2's end-record flush then *completes the dead dump-1 session*: verification sweep + `0xDE` marker splice land on the truncated `d1.hprof` (wrong file). Every subsequent dump is refused — the deferred session claim never releases.
- **Root cause:** the deferred (doit-only) session model completes exclusively on the flush hook seeing `HPROF_HEAP_DUMP_END` (0x2C). On the error path `DumpMerger::merge_done()` skips the end record (`_has_error`), so the trigger never fires. Only the `doit` tail's `seen==0` fallback released the claim; with `seen>0` (header flushes already happened) nothing released it.
- **Fix ("FileWriter destructor sewer"):** also patch the `FileWriter` destructor vtable slots (D1 complete at slot 0, D0 deleting at slot 1 — the Itanium layout, verified at runtime). The main dump writer is destroyed exactly once on every success and error path (`delete _writer` inside `~DumpWriter`). The wrapper identifies the *main* writer by probing `FileWriter::_path` (+8 after the vptr; heapDumperCompression.hpp layout, probe-validated) against the captured dump path — parallel-dump segment writers never finalize. An unfinished session is abort-finished (no sweep, no marker; in-stream zeroing up to the failure point still stands) and the claim released. An inline `HeapDumper::dump` trampoline wrapper was tried first and abandoned: libjvm `__TEXT` is max-prot r-x on macOS (`vm_protect` RWX → `KERN_INVALID_PROTECTION`, kr=2).
- **Note:** the Mach-O symbol subtlety from AGENTS.md rule 9 bit live here — the deleting-dtor symbol must be queried as `__ZN10FileWriterD0Ev` (double underscore); `_ZN…` is stripped once by `find_symbol` and never matches.
- **Validation:** RAM-disk repro — post-fix: dump1 ENOSPC abort-finish logs `main dump writer destroyed with session open — finalizing`; dump2 produces a real 19 MB dump (validated: zero prim arrays, marker present) repeated through dump3; `make test` PASS, `pytest -k heap_dumper` PASS, `/tmp/hds_adv3.sh` full battery PASS (fail=0).

### Bug 2 (MEDIUM, shared helper): `hp::NativeRegistrar::on_class_prepare` dropped the `RegisterNatives` result — any app with a default-package `Demo` class dies at startup

- **File:** `hotpatch/hotpatch_jni.h`
- **Found by:** round-12 teammates (t2) — method-call-counter and intrinsic-killer sweeps both hit it; the same flaw affected every `NativeRegistrar` user: heap-dumper-sanitizer, suspend-immunity, dcmd-policy.
- **Repro (heap-dumper-sanitizer):** a default-package `Demo.java` *without* the agent's native declarations; `java -agentpath:libheap_dumper_sanitizer.dylib Demo` → `Unable to initialize main class Demo; Caused by: java.lang.NoSuchMethodError: Method Demo.zeroedArrays()J not found`, exit 1. (Confirmed pre/post fix: rc=1 / rc=0.)
- **Root cause:** `RegisterNatives` throws `NoSuchMethodError` when the class lacks a declared native; the pending exception escaped the JVMTI ClassPrepare callback and failed class initialization.
- **Fix:** check the `RegisterNatives` result; on failure `ExceptionCheck` + `ExceptionClear` + `HP_ERR` ("Java API unavailable for this class"). The class — and the app — now survive; the agent's Java counters are simply absent for it. Default-package classes named `Demo` are extremely common in app scaffolding, which is what makes the silent app death more than cosmetic.
- **Validation:** repro reaches `main` post-fix (rc=0); heap-dumper-sanitizer `make test` PASS (the agent's own `Demo` class still registers its natives — positive control intact).

### Bug 3 (LOW, build hygiene): `hotpatch_jni.h` edits never triggered agent rebuilds

- **File:** `common.mk`
- **Symptom:** `make -C <agent-dir>` printed `Nothing to be done` after a hotpatch_jni.h-only change; the first post-fix rebuild attempt for Bug 2 silently skipped the agent (stale dylib shipped to a repro run).
- **Root cause:** `HOTPATCH_H` (the shared prerequisite listed by every agent Makefile) tracked only `hotpatch/hotpatch.h`.
- **Fix:** `HOTPATCH_H := $(wildcard $(REPO_ROOT)/hotpatch/*.h)`.
- **Validation:** after touching only hotpatch_jni.h, the agent rebuilds.

### Round-12 teammate-fixed bugs on other agents (full detail in the sweep reports)

- **gc-toggle (t1, MEDIUM):** the `G1CollectedHeap` `InstanceVtablePatch` was applied to `Universe::_collectedHeap` without class-identity verification — on Serial/Parallel/ZGC it silently swallowed explicit GCs even though the agent claims G1-only (all four heap classes inherit identical vtable slots, so the patch *looked* correct). Fixed by verifying the live heap object's vptr against the `G1CollectedHeap` vtable address point; non-G1 degrades with one INFO line. Also added a fail-closed runtime layout probe for the hard-coded `VM_CollectForAllocation` field offsets (round-7's class of bug: a future JDK layout shift now loudly disables allocation suppression instead of corrupting heap operations).
- **method-call-counter (t2, HIGH):** hot callers inlined the target method, silently losing up to ~70% of counts (e.g. `W.plain` 69,628/100,000) — `set_not_compilable` does not stop C1/C2 inliners. Fixed by also setting `MethodFlags::dont_inline` (bit 12 of the same status dword); revert clears only the bits this agent set. Round-9 ClassPrepare slot-table race re-verified exact in 55 storm runs (`-XX:CICompilerCount=2` + overlap variants). Plus: the 17th+ `method=` target now logs (was silently dropped).
- **intrinsic-killer (t2, MEDIUM/LOW):** agent-local checked `RegisterNatives` (same root cause as Bug 2 above, before the shared fix landed), and corrected the README's blanket bit-identical claim — C2's aarch64 `sin`/`cos` stubs differ from the fdlibm bodies by exactly 1 ulp on ~6% of inputs (spec-allowed for `java.lang.Math`; StrictMath untouched).




### Bug 4 (LOW, hardening): post-dump finalize reopened the dump **by name**, twice — a classic TOCTOU

- **File:** `experiments/heap-dumper-sanitizer/heap_dumper_sanitizer.cpp`
- **Issue:** `verify_and_repair_dump` and `splice_marker_into_file` each did `open(path)` + `sniff_dump_file(path)` (a third path open) after the JVM had closed the dump. Any process able to `rename()` over the dump path in between would have made the agent rewrite (verification sweep `pwrite`s) or splice a 23-byte marker into an unrelated attacker-chosen file.
- **Fix:** the finalize path now opens the finished dump exactly once (`O_RDWR`) and performs sniff (content-based, unchanged) + verification sweep + marker splice through that single fd; the fd pins the inode of the file the JVM wrote regardless of path swaps. (`sniff_dump_file(path)` → `sniff_dump_fd(fd)`; verify/splice take the fd.)
- **Validation:** `make test` PASS (marker + zeroing assertions cover the spliced file), soak battery (5× make test + 2× adversarial/ENOSPC/VMDeath battery) PASS, scoped pytest PASS.


## 2026-09-26 (round 11) — heap-dumper-sanitizer: completion now keyed to the HPROF end record (DumpMerger runs after doit()); marker/sweep no longer destroy jmap/OOM dumps; gzip handling sniffs content, not file names
### Bug 5 (MEDIUM, shared infra): `hp::build_void_counter_stub` lost increments under concurrency (plain LDR/ADD/STR)

- **File:** `hotpatch/aarch64_method_stubs.h`
- **Issue:** the emitted counter stub used a plain `LDR/ADD/STR` read-modify-write. When >1 CPU executes the stub concurrently (patched Method* entry stormed under `-Xint`), increments are silently lost (measured by t1: ~80k of 200k calls counted, 16 threads, 3 runs) and the plain STR races with C++ `std::atomic<uint64_t>` readers.
- **Fix:** stub now emits an `LDXR/ADD/STXR` exclusive retry loop (encodings cross-verified against the system-gc-interceptor local copy which already passed 12/12 storms). Added a doctest regression in `hotpatch/tests/test_robustness.cpp` (asserts the emitted code contains LDXR/STXR and that an 8-thread × 200k fetch_add storm is exact). system-gc-interceptor's local atomic builder can later delegate to this helper (no behavior change there).
- **Validation:** `make -C hotpatch tests test` → 26283 assertions pass.



**Class:** "the VM op returned ⇒ the file is complete" assumption; format detection by file suffix; second-phase bytes fed to the wrong parser; per-session vs cumulative counter drift; incomplete strict whitelists.

Round 11 hardened `heap-dumper-sanitizer`'s completion model after a full-file
structural re-validation campaign ("test honestly, not just quickly"):

- **Marker splice / sweep raced the merge phase and corrupted every
  jmap-attach and OOM dump.** `HeapDumper::dump()` runs
  `DumpMerger::do_merge()` **after** `VM_HeapDumper::doit()` returns, on the
  caller's thread; the previous design finished the session at `doit()`
  return, so the 23-byte 0xDE marker was spliced into a file that still had
  only header+metadata, and the merge then appended all heap segments behind
  it. Every record shifted by 23 bytes → parser-visible misalignment → the
  dump was unopenable. Worse, the *previous round's own* OOM artifact
  (507 MB) was already corrupted and nobody noticed: the old leak check was a
  64 KiB-run regex that says nothing about structure. Caught by a new strict
  Python HPROF validator (full sub-record walk, zero-PA accounting, EOF
  exactness) which the campaign now requires on every dump. Fix: sessions
  complete when the flush hook sees the `HPROF_HEAP_DUMP_END` (0x2C) record
  drain from the main writer (equivalently the final 9-byte end flush) —
  i.e. after the merge — for all four entry wrappers (dcmd execute, JMM
  `DumpHeap0`, jmap attach, OOM/GC-triggered doit-only paths).
- **gz detection keyed off the file *suffix***: `jcmd GC.heap_dump -gz=6
  <name-without-.gz>` writes a perfectly valid gzip stream into an arbitrary
  name; the verification sweep re-parsed deflate bytes as HPROF and
  `pwrite`-zeroed hallucinated "prim arrays", and the marker splice inserted
  23 bytes into the middle of the gzip stream — the dump was destroyed.
  Fix: content sniff (`JAVA PROFILE 1.0.2` vs `1F 8B`) for both sweep and
  splice; validated by decompressing-and-validating gz dumps with arbitrary
  names.
- **gz merge phase fed gzip member bytes to the HPROF parser** (`DumpMerger`
  copies compressed chunk files through the main writer with the compressor
  off). The lenient parser could hallucinate `PRIM_ARRAY_DUMP` records inside
  deflate data and zero compressed payload bytes in-buffer. Never observed in
  practice, but purely luck — fixed by freezing a stream's parser state when
  a flush starts with `1F 8B` (the main writer never splits mid-record, so a
  flush-start `1F 8B` unambiguously means merged gzip bytes) and completing on
  the exact 9-byte end record instead.
- **The strict-mode layout-discovery tag whitelist lacked 0x2C**
  (`HEAP_DUMP_END`): a dump small enough to land its entire stream in the
  first flush (sub-1 MiB total) would fail the trial parse and flip the JVM
  into the blinding (fail-closed) state. Completed the whitelist for JDK 25's
  full top-level tag set.
- **JNI counters claimed per-session values but the demo checks assumed
  cumulative ones** (flaky under GC), and the merge phase double-counted
  bytes it had already zeroed. Counters are now cumulative process-wide
  totals and count only blocks that actually contained non-zero data.
- Double-loading the agent (`-agentpath` twice) is now documented to fail
  startup deliberately (the second instance cannot find its vtable slots and
  rolls back), rather than half-patching.

---

## 2026-09-26 (round 10) — heap-dumper-sanitizer: hard-coded DumpWriter offsets replaced by runtime layout discovery; fault in "did _pos reset?" confirmation accepted dead fields; embedded-writer path held deep; post-dump verification sweep added

**Class:** JVM-internal struct observation without a provenance anchor (AGENTS.md rule 5 spirit), confirming-by-induction on value equality, and "the same class everywhere" assumption broken by SapMachine's OOM writer embedding.

Round 10 rebuilt the agent's struct knowledge from scratch. Neither `DumpWriter`
nor `fileWriter` is present in `gHotSpotVMStructs` (verified against
`src/hotspot/share/runtime/vmStructs.cpp` @ jdk-25+36), so offsets must be
discovered from live values. Three real bugs were surfaced while doing so:

1. **gz-mode buffer ambiguity** — JDK 25's `DumpWriter` carries *three* large
   malloc'd buffers (`_buffer`, plus `_out_buffer`/`_tmp_buffer` for the
   `GZipCompressor` staging at `deflateBound(1M)+1024` and the deflate work
   buffer). A "the object's only big malloc pointer" scan therefore hits 3
   candidates in gz mode and previously failed closed → whole-dump blinding.
   Fixed by content validation: the same HPROF scanner dry-runs the flush
   payload in **strict mode** (file-header magic, top-level tag whitelist,
   valid prim-array element types) for every (buffer, pos) candidate pair —
   zlib staging bytes never survive that, so exactly one buffer family
   remains.

2. **Dead-field `_pos` confirmation race** — when the strict survivors left
   several `size_t` pos-shaped fields (`_pos`/`_size` tie on a full 1 MB flush;
   junk like `_out_pos`/`_tmp_size` for plain writers), the "the real `_pos`
   is 0 after the original flush" check trivially accepted any field that is
   ~always 0 (e.g. `_tmp_size`), which then reported `len==0` for every flush
   — silently passing prim-array bytes through unsanitized. Observed live
   under `-parallel=16` and `-gz=6 -parallel=8` stress as residual `0x41`
   runs in the dump (5/hundreds of bytes-6-figure runs over 400 MB). Fixed by:
   the structural shape rule (real `_pos` is exactly `_size`twin`+8`, a
   clockable anchor dead fields lack), the capacity filter (candidate value
   ≤ usable size of the matching buffer), and the reset check demoted to an
   assertion that fails closed (L_BOGUS → every buffer blinded wholesale) if
   the shape-rule pick is ever contradicted.

3. **OOM-triggered dump path discovery** — `HeapDumpOnOutOfMemoryError` uses
   the dump writer embedded inside `DumperController` on SapMachine 25, and
   its path string sat ~0x140 bytes from `self` (inline `char path[]`),
   beyond the 192-byte scan bound — so the marker splice and verification
   sweep were silently skipped for OOM dumps. Fixed with a wide, probed,
   `access(F_OK)`-validated scan covering both pointer-indirect and inline
   string shapes.

Also added: `verify_and_repair_dump`, a post-dump re-parse of the finished
file with the shared `HprofState` machine that rewrites residual prim-array
element runs via `pwrite`. Signature: log `verification sweep clean` with 0
repairs; anything else is a bug in the in-stream parser, but the dump is
byte-exact regardless (skipped for gz/zip outputs). Stress coverage: jcmd
`GC.heap_dump -parallel=N` × N∈{1,2,3,4,6,8,12,16} × 3 runs each with 400 MB
of `0x41` arrays → 27/27 zero leaks; gz `-parallel=8` × 3 (previously
leaked) → clean; OOM-triggered 507 MB dump → sweep clean + splice present.

## 2026-09-25 (round 9) — method-call-counter: unserialized ClassPrepare patch path (slot-table race); safepoint-logger: malloc'd TLS on the VM-op hot path (rule 8) + raw AddCapabilities (rule 10); jfr-throttle-override: unbounded fprintf from the JFR window hot path (rule 8)

**Class:** concurrency (slot-table claim), re-entrant allocator on a JVM-internal hook, checked-glue bypass, hot-path logging volume.

Round 9 audited every agent **one by one** with mechanism-specific stress
(not the generic battery): toggle churn under allocation pressure for
gc-toggle (11M allocs / 377k suppressed ops, clean), 16 truly parallel class
loaders for method-call-counter (16 distinct stubs, exact counts — clean, but
the code had no protection for it), GuardMalloc churn for thread-hider /
thread-namer (48 dead-thread patches abandoned, zero bad reverts), HPROF
dump verification for heap-dumper-sanitizer (4 sessions, zero leaked
payloads, marker spliced), chunk rotation + PPL fallback for jfr-gz-writer,
option/HTTP fuzz for vmstructs-probe / math-live, 8-scenario edge battery ×5
and `-XX:-UseCompactObjectHeaders` fail-closed check for npe-stub.

Fixes:

1. **method-call-counter** — `patch_method()` and the `g_targets[]`/`g_slots[]`
   claim ran unsynchronized from `apply_targets_for_class()`. JVMTI delivers
   `ClassPrepare` concurrently on different class-loader threads, and the
   VMInit `GetLoadedClasses` sweep can overlap both; two racing patches could
   claim the same `Slot` or double-patch one `Method*` (the second would
   capture the first's stub as its "original", chaining stubs and
   double-counting, and corrupting the revert chain). The repository's
   16-way parallel-loader harness passed 5/5 (JVMTI appears to coalesce the
   delivery in practice), but nothing in the contract guarantees that, so a
   load-path-only `std::mutex` now serializes the whole done-check + patch
   sequence. Never taken from a hot replacement — rule 8 untouched.

2. **safepoint-logger** — `replacement_prologue` (runs on the VMThread inside
   `doit_prologue`, JVM locks held for GC ops) lazily `malloc`'d a
   `pthread_setspecific` context — a textbook rule-8 violation. Replaced the
   whole `pthread_key_create`/`pthread_setspecific` machinery with a plain
   `thread_local OpCtx` (TLS base-pointer load only, no allocator). Also
   converted the raw `jvmti->AddCapabilities` call to the checked
   `hp::add_capabilities()` wrapper (rule 10); the fallback-to-JVMTI-events
   semantics are unchanged.

3. **jfr-throttle-override** — `replacement_next_window_params` `HP_INFO`-
   logged **every** adaptive-sampling window rotation. The agent pins windows
   to 1 ms, i.e. up to 1000 fprintf's per second from a JFR-internal thread.
   Now logs the first 3 windows + every 65536th. Behaviour verified unchanged
   (`make check`, 3 pytest cases, 10 s run: 14 windows intercepted).

Not-a-bug confirmations (round 9): math-live `arg:999` collapses to the
NORMAL stub (no OOB), ~8 malformed/oversized HTTP bodies fail closed;
npe-stub under `-XX:-UseCompactObjectHeaders` captures zero klass-bits and
the fail-closed guard leaves 50k/50k NPEs untranslated with no crash;
jfr-gz-writer's `JfrChunkWriter::close` InlinePatch legitimately fails on
macOS arm64 (PPL) and the safepoint-op hooks cover the loss;
vmstructs-probe survives 300-token and empty filters; the math-live REPL
exiting on stdin EOF reverts all Method* stubs via VMDeath.

## 2026-09-25 (round 8) — structured-jvm-log-bridge / tty-hijack-ws / tty-hijack-jfr: heap allocation + arbitrary mutexes on the tty-write hot path (rule-8 violations); jfr variant: potential OOB read past LogTag::_name

**Class:** AGENTS.md rule-8 violation — re-entrant allocator/locks from a JVM-internal hot hook, plus an unchecked index read.

Round 8's robustness battery (per-agent GC matrix, `-Xint`/C1-only, ZGC/Shenandoah,
GuardMalloc, double `-agentpath`, option fuzz — 272 runs) found no crashes, but a
targeted audit of every *replacement* installed into a JVM-internal dispatch slot
found three agents doing exactly what rule 8 forbids while the caller potentially
holds the JVM tty lock:

1. **structured-jvm-log-bridge** `hooked_write` built three `std::string`s and
   moved them into the ring — heap allocation on every tty write.
2. **tty-hijack-ws** `hooked_write` grew `g_log` via `realloc`, grew a
   `std::string` line buffer and did WebSocket frame broadcast (send(2),
   base64 → more allocation) inline from the write hook.
3. **tty-hijack-jfr** `hooked_tty_write`/`hooked_xlog_write` built
   `std::string` entries; `tags_from_tagset` also indexed
   `LogTag::_name[tag_id]` with an **unbounded uint32 from a live JVM struct**,
   checking for null only *after* the OOB read, and `level_name()` allocated a
   `std::string` from the xlog hook.

Fixes (all three): entries are fixed-size POD buffers (truncate-on-overflow,
`copy_field`), drops are counted instead of growing, `tags_from_tagset` clamps
`tag_id ≤ 512` before the table read and bounds the joined label by the
destination buffer, and `tty-hijack-ws` gained a pump thread: the hook only
assembles lines into a fixed POD ring; frame building + `send(2)` happen off
the tty path (with a bounded 32-line batch — a full 512×1 KiB stack pop would
have exceeded macOS's 512 KiB default secondary-thread stack).

**Validation:** `make check` for both agents, all three variants clean under
GuardMalloc (`-XX:-UseCompressedOops -XX:-UseCompressedClassPointers`).

**Battery tripwires that were checked and classified NOT bugs:**
`gc-toggle` exits 1 on non-G1 GCs (G1-only by design, patches simply never hit);
`intrinsic-killer` fails its own demo under `-Xint`/C1-only (vetoing C2
needs C2); `structured-jvm-log-bridge` is blind under `-Xint` because
`-XX:+PrintCompilation` emits nothing and `-Xlog:gc:stderr` flows through the
separate *stderr* defaultStream instance, not `_tty` (the instance patch only
covers stdout); `heap-dumper-sanitizer` under GuardMalloc fails because its
demo spawns a **nested JVM** that inherits `DYLD_INSERT_LIBRARIES` but not the
`-XX:-UseCompressed*` flags (compressed class space won't map under gmalloc);
double `-agentpath` of the same vtable-patching agent fails **closed**: the
second `find_vtable_slot` scan can't find the original entry (slot already
patched) so `Agent_OnLoad` returns `JNI_ERR` and the JVM refuses to start.
`method-call-counter` (`method=NoSuchClass.foo`, `method=`), `thread-hider`
(`=main,,unknown-thread`), `dcmd-policy` (`rate-limit:notanumber`),
`vmstructs-probe` (`=`), `jfr-gz-writer` (`output=/no/such/dir/x.jfr.gz` →
clean "gzopen failed" error), and `tty-hijack` (`logdir=/no/such/dir`) option
fuzz all degrade gracefully with no crash.

---


## 2026-09-25 (round 7) — thread-hider (+ thread-namer): VMDeath vtable-revert on already-freed JavaThread objects — use-after-free write, SIGSEGV under GuardMalloc

**Class:** JVMTI lifecycle gap — `ThreadEnd` is not a guaranteed delivery.

thread-hider kept `InstanceVtablePatch` entries keyed by native `JavaThread*`
and relied solely on `VMDeath` to revert. Two layered defects:

1. Threads that exit while the VM is shutting down (or when scheduling is
   heavily perturbed — e.g. GuardMalloc slows everything) **never post
   `ThreadEnd`**. Observed deterministically: 5 of 5 churned victims had no
   `ThreadEnd` under GuardMalloc; even on a normal run, 1–2 of 5 were missed.
2. Those entries survived to `VMDeath`, where `InstanceVtablePatch::revert()`
   wrote the original vptr into the **freed** `JavaThread` object. Under
   macOS GuardMalloc (freed chunks unmapped) this is a deterministic
   `SIGSEGV` in `revert()` ← `on_vm_death` ← `JvmtiExport::post_vm_death`.
   thread-namer shared the same pattern (its `VMDeath` "restored N" included
   possibly-dead entries after missed `ThreadEnd`s); same root defect.

Sub-bugs discovered on the fix path (trap for future agents):

- JVMTI **`GetThreadInfo` returns `JVMTI_ERROR_NONE` for terminated threads**
  when the Thread oop is still valid (jvmtiEnv.cpp oop-fallback) — useless as
  a liveness probe. **`Thread.eetop` is likewise not zeroed promptly**, so it
  still points at the freed JavaThread. The reliable probe is
  `GetThreadState` (`TERMINATED` state / `THREAD_NOT_ALIVE` error).
- Skipping the explicit `revert()` is not enough:
  **`~InstanceVtablePatch()` reverts again via RAII** — the crash just moves
  from `on_vm_death` into the destructor. Added `InstanceVtablePatch::abandon()`
  to hotpatch.h: deregisters + disarms the vptr write so only the agent-owned
  fake vtable copy is freed (the dead object's stale vptr vanishes with it).

**Fix:** both agents now (a) unhide/unpatch on `ThreadEnd` (added the missing
subscription in thread-hider), (b) hold a JNI global ref per patched thread,
(c) at `VMDeath` probe liveness with `GetThreadState` — revert live threads,
`abandon()` dead ones. thread-hider also gained the standard `g_cleaned`
VMDeath/Agent_OnUnload idempotency guard. GuardMalloc churn runs (3×) exit 0
with "5 dead-thread patch copie(s) freed"; regression test
`test_thread_hider_no_use_after_free_at_vmdeath` (macOS, GuardMalloc) added.

## 2026-09-25 (round 7) — gc-toggle / heap-dumper-sanitizer: hard-coded HotSpot struct offsets with zero runtime validation (AGENTS.md rule-5 spirit)

Both agents baked private-field offsets into patched-object writes with no
first-use verification: gc-toggle wrote `VM_CollectForAllocation::_result`
through `op+0x28`, heap-dumper-sanitizer parsed/zeroes `DumpWriter._buffer`
(`+0x08`), `_pos` (`+0x18`) and chased `_writer@+0x28`/`_path@+0x08`. Confirmed
against SapMachine 25 sources: the offsets are **correct today** (derived from
`gcVMOperations.hpp` / `heapDumper.cpp` layout), and the fields are provably
**not exported in `gHotSpotVMStructs`**, so rule-5 runtime discovery is
impossible — but on any JDK layout shift the agent silently corrupts a live VM
op / dump-stream buffer instead of backing off.

**Fix (both):** first-use runtime layout probe + fail-safe. gc-toggle validates
`_word_size@0x20` (0 < ws < 2^33) and `_result@0x28 == null` (ctor-invariant)
before its first suppressed op, otherwise permanently degrades to forwarding
the real GC. heap-dumper-sanitizer validates `_size@0x10 == 1 MB`
(`io_buffer_max_size`, set unconditionally in the `DumpWriter` ctor) and
`_pos <= _size` before touching buffer contents; on mismatch the sanitizer
deactivates for the JVM lifetime with a loud error instead of misinterpreting
foreign memory. Both probes never dereference the probed pointer. Comments now
record the full header derivation chains. method-call-counter's
`Method::_flags@0x30`/`0x300` bits were audited and left as-is: disassembly-
verified, write-then-restore-own-bits-only, and masked-bits validation has no
reliable runtime signal.


## 2026-09-25 (round 6) — heap-watermark-hooks: Java callbacks executed on the VMThread at a safepoint — JVM crashes (SIGILL) as soon as a callback allocates

**Class:** VM-internal hot path doing Java work — a direct AGENTS.md rule-8
violation that only bites on realistic (allocating) callbacks, so the old
tests (print-only listeners) never caught it.

The agent patched `VM_*::doit_epilogue` and ran the **entire hook pipeline on
the VMThread**, inside the safepoint: `CallStaticObjectMethod` (allocates a
`jintArray`), `wantsFullGc`, and the user listener via `CallStaticVoidMethod`.
Adversarial probe: a listener allocating 8M small objects killed the JVM with
**exit 132 / SIGILL, no hs_err**, mid-epilogue; a listener calling
`System.gc()` or `Thread.sleep` would deadlock or freeze every Java thread
until it returned. The documented README example (`log("heap " + pct + ...)
`) allocates strings, so ordinary documented usage was already past the point
of failure.

**Fix:** the `doit_epilogue` replacement is now async-signal-safe — it reads
heap usage, publishes a seq-locked single-slot mailbox snapshot, and
`pthread_cond_signal`s a dedicated worker thread (same pattern as
jfr-gz-writer). The worker (attached at VMInit via
`AttachCurrentThreadAsDaemon`) runs `checkWatermarks`/`wantsFullGc`/`fire`
and the fullGcFirst `JVM_GC` — from a normal attached Java thread where
allocation and nested GC are legal. Cleanup (VMDeath/unload) now signals and
joins the worker before reverting patches and deleting the global ref.
fullGcFirst stays G1-only by design (Serial/Parallel compaction would change
documented fire semantics, not for safety).

**Verification:** new pytest `test_heap_watermark_allocating_listener_survives`
(2M allocations inside the listener — passes, exit 0); manual probes: nested
`System.gc()` in a listener survives; a 2 s blocking listener no longer stalls
GCs (10 forced GCs finish in 688 ms during the block); all 9 pre-existing
heap-watermark tests unchanged and green.

---

## 2026-09-25 (round 6) — dcmd-policy: every test run deposited a `hotspot-pid-*.jfr` file into the repo directory

**Class:** test hygiene / artifact pollution.

`Demo` scenario `jfr` ends with `JFR.stop name=dcmdPolicyDemo` — without a
`filename` parameter, JFR.stop **dumps the recording to
`hotspot-pid-<pid>-id-<id>-<ts>.jfr` in the CWD**. And even before that,
`JFR.start` (disk recording, no filename) already pre-creates an empty
`hotspot-pid-*` placeholder in the CWD. The demo harness works from the repo
directory, so by round 6 the working tree had silently accumulated **157 stray
`.jfr` files** (one per test/pytest run), untracked, never cleaned
(`make clean` had no rule for them).

**Fix:** the demo now passes explicit `/tmp/dcmd-policy-demo-*.jfr` filenames
to both `JFR.start` and `JFR.stop` and deletes dump files afterwards;
`make clean` removes any leftover `hotspot-pid-*.jfr`. Confirmed `make test`
leaves zero files in the agent directory. Policy behaviour itself was
verified adversarially first and is sound: `jfr_stop=refuse` genuinely blocks
JFR.stop (recording survives per `JFR.check`), `thread_dump=refuse` returns an
empty-but-successful jcmd reply, and the MBean request path (`src_mbean`) is
intercepted and counted correctly.

---
## 2026-09-25 (round 5) — thread-dump-spy: 2 of 3 claimed trigger paths silently never intercepted

**Class:** the round-4 class, found again in a second agent — quiet
partial-coverage of concrete vtables while the claim says "all".
The agent patched only `VM_ThreadDump::doit` and the README/demo asserted
"jstack, jcmd Thread.print, and ThreadMXBean.dumpAllThreads all monitored".
Empirical probe (one JVM, four triggers while counting spy events):
`jcmd Thread.print`, `jcmd Thread.dump_to_file`, `jstack`, SIGQUIT — **zero**
spy hits. Only `ThreadMXBean.dumpAllThreads` goes through `VM_ThreadDump`.
Since JDK 24 the dcmd/attach paths execute `VM_PrintThreads` +
`VM_FindDeadlocks`, each dispatched through its own concrete vtable (verified
via `otool` on `ThreadDumpDCmd::execute` and the attach `thread_dump` fn, then
confirmed at runtime). The existing test passed because the demo's MXBean
dump still fired and `count >= 1` masked the missing coverage.
**Fix:** patch `doit()` on all three concrete op classes with per-class hooks
and class-tagged reporting; `make check` and the pytest now require a hit
from each class. Note: was unfixable-by-assertion before because the weak gap
("what triggers produce hits?") was never probed.

## 2026-09-25 (round 5) — round-4 safepoint-logger fix itself: 2 of 9 classes actually hooked; 1 class never existed

**Class:** wrong static anchor + dead-stripped symbol, masked by anchor-probe
ERRs being acceptable. The round-4 fix's static table assigned the
`VM_GC_Operation` impl anchor to `VM_G1TryInitiateConcMark`/`VM_G1Pause*`,
which derive straight from `VM_Operation` — their vtables have no
`VM_GC_Operation::doit_prologue` slot, so 4 of the 9 entries silently skipped.
`VM_SystemGCOperation` was listed but is dead-stripped out of SapMachine 25
(System.gc dispatches `VM_G1CollectFull` directly under G1). The load banner
truthfully said "2 concrete VM op classes" but no test asserted the count.
Additionally the fix only covered G1: under `-XX:+UseSerialGC` /
`-XX:+UseParallelGC` the agent logged *zero* named ops (the Serial/Parallel
op classes weren't in the table); under ZGC only a handful of phases ran VM ops.
**Fix:** anchor probed per class (`VM_GC_Operation` → `VM_Operation`, probe
ERRs muted); table extended to Serial (`VM_SerialGCCollect`,
`VM_SerialCollectForAllocation`), Parallel, generic, and Z safepoint-phase
ops plus `VM_PrintThreads`/`VM_FindDeadlocks`, dropping dead
`VM_SystemGCOperation`. 11 concrete classes hooked under default G1; named
lines now appear under Serial, Parallel (incl. their System.gc ops) and Z
(`ZMarkFlushOperation`). New pytest matrix test pins named coverage per
collector.

## 2026-09-25 (round 5) — Makefile test recipes: greps chained with `;`, so intermediate failures were masked

**Class:** too-weak success assertion at the shell level. Ten agent Makefiles
built the check as `output=$(java ...); printf|head; printf|grep -q PAT1;
printf|grep -q PAT2; ...` — with `;` separators, every failing intermediate
grep was discarded and the recipe returned the LAST grep's status. The old
thread-dump-spy check demonstrably passed while asserting a string
(`VM_ThreadDump::doit patched at slot 0`) that the agent no longer even
prints.
**Fix:** `set -e` prepended to every `pipefail` recipe; the rewritten
thread-dump-spy check uses an rca() helper that exits non-zero on the first
miss. Root `make check` now genuinely gates on every intermediate grep.

### Round-5 probes that found NO bug (documenting the boundary)

- **Late attach is not reachable**: `jcmd JVMTI.agent_load` refuses all repo
  agents with "Agent_OnAttach is not available" — so the
  wire-everything-into-VMInit pattern (gc-toggle, jit-suppressor) cannot
  silently go dormant post-startup today. Watch this if Agent_OnAttach is
  ever added.
- **GraalVM 25** (`25.0.3-graal`): method-call-counter patches and reverts
  correctly via `gHotSpotVMStructs` runtime discovery — no offset bug.
- **Makefile-hardening gotcha found while fixing:** recipes that capture
  `output=$(java ...)` where the demo *intentionally* exits non-zero must not
  be hardened with `set -e` — verified none of the affected recipes rely on a
  failing java exit inside the guarded chain.


## 2026-09-25 — safepoint-logger: base-vtable patch silently inert (agent's core feature never fired)

**Class:** architecture-level no-op hidden by a too-weak success assertion.
The agent patched `doit_prologue`/`doit_epilogue` in the **abstract**
`VM_Operation` vtable. Virtual dispatch always goes through the *concrete*
subclass vtable (each holds its own copy of inherited slots), and every op
family overrides the hooks somewhere in its chain — G1/GC ops via
`VM_GC_Operation`, `VM_ThreadDump` with its own override. Probed empirically:
30×`System.gc()`, `jcmd Thread.print`, `jcmd GC.heap_dump` produced **zero**
named VM-op lines — only the unnamed JVMTI `GC` fallback printed. The old
tests accepted "any `[safepoint]` line", so the fallback masked the dead
primary path for the entire life of the agent.
**Fix:** patch concrete op vtables individually (9 op classes), anchored by
implementation class (`VM_GC_Operation` for the G1/SystemGC family,
`VM_Operation` for ThreadDump/HeapDumper), with a reverse map
(vtable → originals) so replacements call the family-correct original.
`[safepoint] G1CollectFull` lines now appear. Makefile `check` + pytest
assertions tightened to require *named* op lines so the fallback can never
mask an inert hook again.

### Round-4 adversarial results (otherwise)
- **tty-hijack base + tty-hijack-jfr stacked**: both install
  `InstanceVtablePatch` on the same `_tty/defaultStream` singleton (JFR
  variant also patches `LogStdoutOutput`/`LogStderrOutput`) — hooks chain
  correctly, capture written, SIGQUIT stable, clean shutdown.
- **math-live control-plane fuzz**: 3 threads × hundreds of concurrent
  `/control` POSTs (mode flips, random override, malformed bodies) while a
  workload runs `Math.*` — atomic Metaspace stub swaps are crash-free; the
  server keeps answering. NOTE: while a "lying" mode is active, JDK
  internals (`StringConcatFactory`, `SourceLauncher`, lambda metafactory)
  call `Math.min/max` themselves → the *application* dies with confusing
  exceptions (`BootstrapMethodError`, NPE in `Throwable.setStackTrace`).
  That is by-design demo fallout, not an agent bug; hunting guideline:
  assert **native-level** stability (no `hs_err`, no signal death), never
  Java-side success under active lying modes.
- **gc-toggle OOM-forwarding boundary**: `-Xmx96m -Xms16m` `GcToggleOverflow`
  asserts suppression forwards real GCs when the heap truly fills and the
  `OutOfMemoryError` surfaces (`suppressed=N forwarded=M oom=true`).

## 2026-09-25 — math-live: double-load server-port race (server thread read shared `g_http_port` global)

**Class:** cross-agent-instance race; nondeterministic lost bind on double
`-agentpath` load. macOS `dlopen` caches by absolute path, so loading
math-live twice yields ONE shared image — both `Agent_OnLoad` calls write the
same `g_http_port` static. The first server thread read that global only when
it finally ran, so under scheduler pressure load #2's port could overwrite it
before thread #1's `bind()` → both threads raced for the second port and the
first port silently never served (flaky: passed in isolation, failed in the
loaded full suite). Probed via the new
`test_math_live_double_load_two_ports` and reproduced under full-suite load.
**Fix:** `math_live_agent.cpp` now passes the port as the server-thread
argument captured at each `Agent_OnLoad` — no global read in the thread.
Driven to 10/10 passes under repetition after the fix.

Round-3 adversarial results otherwise: gc-toggle idempotent double-toggle +
4-thread toggle storm under System.gc() pressure — solid; allocation-tracker
+ gc-toggle in BOTH -agentpath orders (InstanceVtablePatch vs shared
VtablePatch overlapping the G1 vtable) — no hook shadowing, both count, both
revert; heap-watermark listener throwing — contained by the Java
`HeapWatermark.fire()` try/catch (native `ExceptionClear` is the second
layer), JVM survives; method-call-counter under `-Xint` — exact counts;
tty-hijack double-loaded — per-instance vtable copies chain correctly, one
capture, no crash; gc-toggle double-loaded — second VMInit refused by the
`InstanceVtablePatch::prepare` "patch already prepared" guard, shared state,
single revert — stable.

## 2026-09-25 — tty-hijack README: `-Xlog:gc` listed as captured, but Unified Logging bypasses `tty`

**Class:** documentation bug discovered by adversarial signal/capture testing.
The README claimed `-Xlog:gc` lines end up in the gz capture. Empirical check
(SIGQUIT-fills-buffer → SIGTERM-flush probes, plus PrintCompilation counter-
probes) showed unified logging writes stdout via `jio_*` and never touches the
`tty` global, so GC lines silently never appear in the capture. SIGTERM *does*
fire JVMTI VMDeath on OpenJDK 25 (shutdown-hook path), so signal-shutdown
capture works as designed; an empty ring buffer intentionally writes no file.
Fixed the README to state the real contract (PrintCompilation/deopt/SIGQUIT
thread dumps captured; UL bypasses; SIGKILL/JVM abort uncapturable) and pinned
the whole lifecycle with `test_tty_hijack_sigterm_captures_and_reverts`
(SIGQUIT → JVM alive + buffer filled → SIGTERM → rc 143 + gz contains
"Full thread dump").

Also in this round: confirmed (via new hostile-input tests) that the math-live
embedded HTTP server survives binary garbage / truncated / oversized / malformed
requests without taking the JVM down, that a second tty-hijack-ws instance
survives a port conflict, that all option-parsing agents tolerate bogus option
strings, that allocation-tracker reverts cleanly under Epsilon GC, and that
loading the npe-stub mode-1 agent twice is safe (second agent's fail-closed
guard sees already-translated classes and refuses).

## 2026-09-25 — npe-stub mode 1 wrong narrowKlass mask (deterministic JVM crash)

### Bug: mode 1 klass surgery used 20-bit mask at shift 44 instead of 22 bits at shift 42
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/npe-stub/npe_hijack.cpp`
- Area: Mode 1 (`NPE_MODE == 1`) — JVMTI `Exception` callback + markWord narrowKlass surgery
- Symptom: `java -agentpath:libnpe_hijack_mode1.dylib -cp npe-stub TestNPE 1` died deterministically with SIGSEGV (exit 134) in `LinkResolver::runtime_resolve_virtual_method` right after "Mode 1 — intercepting NPE, mutating klass to ISE", instead of the advertised `NPE → IllegalStateException` translation. Not covered by any runtime test; only a build test existed (`test_npe_mode1_builds`), so the defect was invisible to CI. (Found during a third full-agent verification sweep on SapMachine 25 / aarch64 / macOS 26.)
- Root cause: `KLASS_MASK = 0xFFFFF00000000000` assumed the compact-header narrowKlass field at markWord bits [63:44] (shift 44). Per `markWord.hpp` (JEP 450: `klass:22 | hash:31 | unused_gap:4 | age:4 | self-fwd:1 | lock:2`) the field is 22 bits at shift 42 — bits [63:42]. The wrong mask silently dropped klass-id bits [43:42]; on SapMachine 25 builds where the NPE/ISE narrowKlass ids differ in those bits (`001ea4…` vs `01000c…`), the mutated oop had a garbage klass. It only ever worked on builds where both ids coincidentally agreed in bits [43:42].
- Fix: `KLASS_MASK = 0xFFFFFC0000000000` (verified: mutation output is now byte-identical to a real ISE prototype header, `0x01000c0000000001`), plus a fail-closed guard: both classes' narrowKlass bits are captured at `VMInit` and `mutate_klass_to_ise` refuses to write on any layout mismatch (repo rule 7 — no corrupt object headers), turning future layout drift into a logged no-op.
- Regression coverage: `test_npe_stub_mode1_klass_surgery_translates_npe` in `tests/test_agents.py` (exit 0, surgery ran, `Caught IllegalStateException`, no fatal error); `make -C npe-stub check` now runtime-asserts mode 1 in addition to mode 0; `make -C npe-stub test` now runs both safe modes as the README always claimed.
- Edge sweep addendum (same day, `TestNPEEdge.java` + 8 pytest tests): probed subclasses (fail-closed guard refuses — klass bits differ), 50k JIT-stress (all translated), identity-hash preservation (bits [38:8] untouched), monitor-locked throw (surgery survives unwind on SapMachine 25), multi-threaded throws (16k/16k translated), `-XX:-UseCompactObjectHeaders` (klass bits read as 0 → mode 1 disengages silently, no header writes). One characterized limitation, not a bug: a `try`/`catch` in the *same* frame as the throw dispatches by the original NPE type (the interpreter selects the handler before the JVMTI Exception event posts), so the NPE catch block receives an ISE-typed object — coherent (field-less siblings), no crash; previous README wording claiming the event "fires before any handler is searched" was over-broad and has been corrected.

## 2026-09-21 — hotpatch `InstanceVtablePatch` lifecycle/state bugs

### Bug 1: `is_active()` reported prepared patches as active
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::is_active()`
- Symptom: after `prepare()`, `is_active()` returned true even though no object vptr swap had happened yet.
- Root cause: active state was inferred from non-null internal pointers populated during preparation rather than actual installation state.
- Fix: added explicit installation tracking and changed `is_active()` to reflect installed state only.
- Regression coverage: lifecycle tests in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp` now distinguish prepared vs applied vs reverted state.

### Bug 2: staged `commit()` with no patched slots was not a true no-op
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::commit()`
- Symptom: `prepare(); commit();` without any `patch_slot()` could still transition patch state in a misleading way.
- Root cause: `commit()` did not require evidence of any staged modification.
- Fix: introduced/used `dirty_` so `commit()` only installs when at least one slot has actually been modified.
- Regression coverage: `InstanceVtablePatch commit without any patched slots is a no-op` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

### Bug 3: revert/apply cycle exposed inconsistent active-state model
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::{apply,revert,is_active}`
- Symptom: an attempted `is_active()` fix based on `orig_vtable` broke valid revert→apply behavior because `revert()` clears `orig_vtable`.
- Root cause: pointer fields were overloaded to represent both saved state and installation state.
- Fix: added explicit `installed_` tracking set by `commit()`/`apply()` and cleared by `revert()`.
- Validation: `make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch test` passed after the fix.

### Bug 4: `saved_slot()` became unusable after `revert()`
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::{revert,saved_slot}`
- Symptom: after a valid prepare→patch→commit→revert cycle, `saved_slot()` returned `nullptr` instead of the original saved function pointer.
- Root cause: `revert()` cleared `orig_vtable` and `nslots_` even though the object intentionally preserved other staged metadata for later `apply()`.
- Fix: `revert()` now clears only installation-state fields and preserves saved vtable metadata (`orig_vtable`, `nslots_`).
- Regression coverage: `InstanceVtablePatch saved_slot remains available after revert for staged metadata` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

### Bug 5: repeated `prepare()` silently replaced staged state and leaked the old vtable copy
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::prepare()`
- Symptom: calling `prepare()` twice on the same patch object succeeded and allocated a new fake vtable copy each time.
- Root cause: `prepare()` had no guard against already-prepared state and overwrote `fake_vtable` without freeing or rejecting the previous allocation.
- Fix: `prepare()` now rejects repeated preparation while a staged vtable copy already exists.
- Regression coverage: `InstanceVtablePatch prepare twice does not replace staged vtable copy` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

### Bug 6: `dirty_` stayed true even after restoring a staged slot back to its original value
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::patch_slot()`
- Symptom: patching a slot to a replacement and then patching it back to the original pointer before `commit()` still caused `commit()` to install the fake vtable.
- Root cause: `dirty_` tracked whether a slot changed from its immediately previous staged value, not whether the staged vtable differed from the original saved vtable.
- Fix: `patch_slot()` now recomputes `dirty_` by comparing the staged fake vtable against the original vtable snapshot.
- Regression coverage: `InstanceVtablePatch patching back to original before commit stays a no-op` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

## 2026-09-21 — hotpatch `VtablePatch` registry lifecycle bug

### Bug 7: `VtablePatch::apply()` restored the slot but left registry inventory inactive
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::VtablePatch::{apply,revert}` and patch registry helpers
- Symptom: after a valid `revert()` → `apply()` cycle, the vtable slot was patched again and `is_active()` returned true, but `log_patch_inventory()` and any registry consumer still saw the patch record as inactive.
- Root cause: `revert()` deactivated the registry entry by slot key, but `apply()` never reactivated that existing record.
- Fix: added `registry_reactivate_by_slot()` and invoked it from `VtablePatch::apply()` after successfully restoring the replacement pointer.
- Regression coverage: `VtablePatch apply after revert reactivates registry entry` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_robustness.cpp`.

## 2026-09-21 — hotpatch registry reactivation follow-up bugs

### Bug 8: `InstanceVtablePatch::apply()` restored the fake vtable but left registry inventory inactive
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::{apply,revert}` and patch registry helpers
- Symptom: after a valid `revert()` → `apply()` cycle, the object vptr pointed back at the fake vtable and `is_active()` returned true, but registry-backed inventory still reported the patch record as inactive.
- Root cause: `revert()` deactivated the registry entry keyed by `vptr_loc_saved_`, but `apply()` restored the object state without reactivating that existing registry record.
- Fix: reused `registry_reactivate_by_slot()` from the vtable fix and invoked it from `InstanceVtablePatch::apply()` immediately after restoring the saved vptr location.
- Regression coverage: `InstanceVtablePatch apply after revert reactivates registry entry` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_robustness.cpp`.

### Bug 9: `InlinePatch::apply()` restored the trampoline but left registry inventory inactive
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InlinePatch::{apply,revert}` and patch registry helpers
- Symptom: after `revert()` → `apply()`, the inline trampoline and bounce stub were rebuilt successfully, but `log_patch_inventory()` and other registry consumers would still consider that patch inactive.
- Root cause: `InlinePatch::revert()` deactivated the registry entry by `fn_saved_`, while `InlinePatch::apply()` restored patch state without reactivating the existing registry record.
- Fix: invoked `registry_reactivate_by_slot(fn_saved_)` from `InlinePatch::apply()` after rebuilding the trampoline/bounce state.
- Validation: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/build/hotpatch_standalone_tests --success` and `make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch test` both passed after the fix.

## 2026-09-26 — Round 14: test-suite readability refactor (no bug — hygiene)

### Refactor: split the 2268-line `tests/test_agents.py` monolith into per-agent modules
- File(s): `tests/test_agents.py` → `tests/conftest.py` + `tests/agents/*.py` (25 modules).
- Motivation: the single file had grown organically over 13 rounds — mid-file imports
  (`gzip`/`socket`/`time` at line ~1162), misleadingly generic heap-watermark constants
  (`EXP_DIR`/`AGENT`/`API_JAR`/`CLASSES`), and mixed concerns (source-hygiene gates,
  build smoke tests, and 19 per-agent behaviour suites interleaved).
- What changed:
  - Shared helpers (`REPO`, `agent_sources`, `lib_ext`, `run`, `agent`,
    `_run_agent_demo`, `_gc_supported`, `_start_sleeper`) moved to `tests/conftest.py`;
    agent modules import them via `from conftest import ...`.
  - One module per agent under `tests/agents/`; aggregate gates split into
    `test_meta.py` (unload/slot/HP-macro gates), `test_hygiene_gates.py` (rules 9/10 +
    their self-tests + the hs_err repo safety net), `test_build.py` (agent builds +
    vtable-slot verification), `test_revert.py` (universal VMDeath revert proof),
    `test_bogus_options.py` (cross-agent option robustness).
  - heap-watermark module constants renamed `EXP_DIR→HW_EXP_DIR`, `AGENT→HW_AGENT`,
    `API_JAR→HW_API_JAR`, `CLASSES→HW_CLASSES` (the generic names were misleading once
    the file was no longer the only context).
  - CI invocation updated: `pytest tests/test_agents.py -v` → `pytest tests/agents -v`.
- Verification (refactor discipline — the 153 passing tests are the spec):
  - Froze the exact collected test-ID set before the move; asserted byte-identical
    test-ID equality (153/153, zero loss, zero duplication) after the split.
  - Full suite green after the move: `153 passed in 111.31s`.
  - No test logic changed — pure move + import/constant cleanup.

### Readability pass (same round, still zero behaviour change)
- Centralised four helpers in `tests/conftest.py` and used them across the HTTP/
  source-launcher tests: `write_sleeper()` (one canonical `Sleeper.java` body,
  replacing six inline copies), `wait_for_port()` (one poll-until-listening loop),
  `post_control()` (one hand-built POST), and `stop()` (terminate→kill finally).
- Hoisted the remaining function-local imports (`gzip`, `socket`, `time`,
  `glob`, `signal`) to module tops; dropped the `import glob as _glob` alias.
- `tests/agents/test_math_live.py::test_math_live_control_plane_race_under_load`:
  folded the three near-identical `hammer()` body branches into one list-indexed
  selection and replaced the duplicated POST-building loops with `post_control`.
- Thorough validation of the refactor: full suite green twice (111.31s, 111.32s),
  **order-independence** proven by running all modules in reverse (`153 passed`),
  and **per-module isolation** proven by running each of the 29 modules alone
  (every one `rc=0`). Import-hygiene sweep found no unused imports.

### Round-19 crash/rule-8 audit (clean) + pyflakes cosmetic fixes

**Crash / rule-8 audit (re-entrant JVM calls from hot paths): clean.** Swept
every agent's hot-path replacement function for banned operations. All JVMTI/JNI
calls sit in safe contexts, not hot paths: structured-jvm-log-bridge's
`NewStringUTF`/`CallStaticVoidMethod` run on a dedicated `pthread_create` drain
thread (off the JVM hot path); intrinsic-killer's `GetClassSignature` is inside
the sanctioned `ClassPrepare` JVMTI event callback; exception-suppressor's
`GetAllThreads`/`GetThreadInfo` are in a setup helper. Every lock used adjacent
to a hook is an agent-owned `pthread_mutex` (async-signal-safe), never a JVM
`Mutex`/`Monitor`. No crash or rule-8 violations found — nothing to fix.

**Cosmetic (pyflakes, 2 real issues):**
- `test_allocation_tracker.py:6` imported `agent` and `run` but used neither
  (only `_run_agent_demo`/`_gc_supported`) → dropped the two unused imports.
- `test_npe_stub.py:201` had a leftover duplicate local `_gc_supported` that
  redefined the one imported from `conftest` at line 7 → removed the dead local.
- Verified: pyflakes clean across all test files, both modules pass (30 tests),
  full suite green.

### Round-20 heap-dump-sanitizer + log-redirector (tty-hijack) findings

**Audit of the heap-dump-sanitizer interceptor: no in-stream parser bug found.**
The PRIM_ARRAY_DUMP walker uses the correct 4-byte element-count field for
HotSpot's HPROF (instance dump 0x21, obj-array 0x22 and prim-array 0x23 all use
u32 lengths/counts; id_size=8 uncompressed).  Verified by cross-reading the
state machine and by generating real dumps — element bytes are zeroed, string
content survives, the 0xDE redact marker is spliced TOCTOU-safely, and the
post-dump file-verify sweep stays 0.  Rule-8: the flush hook allocates
(`new[]`/resize) only inside `VM_HeapDumper::doit` (its own VM operation) while
holding only its own `pthread_mutex` — never a JVM `Mutex`/`Monitor` — so the
rule-8 `malloc`-under-JVM-lock ban is not violated.  The agent is unusually
well-defended (fail-closed BOGUS path, parallel-worker handling, overlap
serialization, TOCTOU fd pinning); no source-level bug warranted a change.

**Real bug found (Demo scaffolding, exposed by the new test): cwd-dependency.**
`Demo.java` forked child JVMs that re-load `OverlapTarget` with a literal
`-cp .` + `.directory(Path.of("."))`, tying the child classpath to the
*invoker's* working directory.  The demo only worked when run from its own
directory and silently broke (`Could not find or load main class OverlapTarget`)
when invoked from any other cwd.  Added `childClasspath()` which resolves the
classpath from `Demo.class`'s own code-source location (falling back to `.`),
and used it for all three child-spawn sites.  The demo is now cwd-independent.

**Coverage gap closed: `-XX:+UseCompressedOops`.**  The suite exercised plain /
gz / MXBean / overlap / parallel / fail-closed dumps but never the compressed-
oops HPROF layout (`id_size==4`, boolean `elem_size==1`, narrower references).
Added `test_heap_dumper_sanitizer_compressed_oops`, which runs the demo under
`-XX:+UseCompressedOops` from a clean tmp cwd and asserts the dump is still
sanitized (`arraySecretPresent=false`, `gzArraySecretPresent=false`,
`markerPresent=true`) and the JVM stays stable.  Verified the agent sanitizes
correctly under this layout (element bytes zeroed, no corruption).

**Log-redirector (tty-hijack) hygiene fix.**  The `make test` / `test-ws` /
`test-quiet` demo targets wrote default-cwd `tty_hijack*.log.gz` into the repo
working directory and never removed them (13 stray artifacts accumulated, only
cleared by `make clean`).  Appended `rm -f tty_hijack*.log.gz` to the three
targets so the demos clean up after themselves; removed the existing strays.
The pytest suite was already clean (uses `cwd=tmp_path`); only the make demos
polluted.  `.gitignore` already covers `*.log.gz`, so these were ignored-but-
cluttering files, not committed content.

Verification: compressed-oops test + full heap-dumper-sanitizer module pass
(2/2); `make -C experiments/heap-dumper-sanitizer test` still passes (cwd path
preserved); no stray `.log.gz`/`.log` artifacts remain after the demo targets.

### Round-20 follow-up: usability + documentation improvements

**Usability (tty-hijack option parser — all three variants).**  The option
parsers silently misbehaved in two ways, both now fixed:

- **Unknown options were silently ignored.**  A typo like `logdr=/tmp` (instead
  of `logdir=`) would parse to nothing, so the agent ran with the default logdir
  and gave no hint the user's setting was dropped.  Both the base agent
  (`tty_hijack.cpp`) and the WebSocket agent (`tty_hijack_ws.cpp`) now print a
  loud `[tty-hijack(-ws)] WARNING: unknown option '<tok>' (ignored)` to stderr.
  The agent never aborts on a bad option — it warns and continues.
- **Empty `logdir=` left the buffer empty.**  `logdir=` (no value) `strncpy`ed an
  empty string into `g_logdir`, which would later make `gzopen` fail and lose
  the capture.  An empty value is now treated as "not specified" and falls back
  to the default `.`.
- **JFR agent option match was substring-based.**  `strstr(options, "quiet")`
  would falsely enable quiet mode on any token *containing* `quiet`.  Switched
  to exact comma-token matching (`strcmp(tok, "quiet") == 0`), consistent with
  the other two agents.

These are pure `Agent_OnLoad`-time setup changes — no hot-path or rule-8
sensitive code touched.  Locked in with two new tests:
`test_tty_hijack_unknown_option_warns_but_does_not_abort` and
`test_tty_hijack_empty_logdir_falls_back_to_default`.

**Documentation.**
- `tty-hijack/README.md`: added an "Option-parser behaviour" subsection
  documenting whole-token matching, the unknown-option warning, empty-`logdir`
  fallback, and the non-fatal bad-`logdir` semantics.
- `heap-dumper-sanitizer/README.md`: added "Running from any working directory"
  (the round-20 cwd-independence fix) and "Compressed-oops coverage" (the new
  `-XX:+UseCompressedOops` test) notes to the Building-and-testing section.

Verification: all 12 tty-hijack tests pass; heap-dumper-sanitizer 2/2 pass;
`make format-check` PASS (56 files).

### Round-21: option-parser sweep across agents (substring matching + unvalidated numeric ports)

A repo-wide audit of `Agent_OnLoad` option parsers found three more real bugs,
all in the same family as the tty-hijack fixes above — substring matching where
whole-token matching is required, and unvalidated `atoi` on a numeric port.

**1. thread-namer / thread-hider dropped target names containing a log keyword.**
Both agents treat the *entire* option string as the target thread name, but
guarded it with `!strstr(options, "quiet") && !strstr(options, "verbose")`.
Because `strstr` is a substring match, a legitimate target thread named
`quiet-worker` (or `verbose`, `trace-foo`, ...) was silently dropped and the
agent fell back to renaming/hiding *all* threads — the exact opposite of what
the user asked.  Verified live: `=quiet-worker` renamed every worker before the
fix and none after.  Fixed by adding `hp::is_log_keyword()` to `hotpatch.h`
(whole-string match on `quiet`/`verbose`/`trace`) and using it in both agents'
`Agent_OnLoad`.  Locked in with
`test_target_name_containing_log_keyword_is_not_dropped`.

**2. math-live / tty-hijack-ws accepted unvalidated numeric ports.**
`g_http_port = atoi(options + 5)` (math-live) and `g_port = atoi(tok + 5)`
(tty-hijack-ws) trusted the option value: `port=abc` → `atoi` returns 0
(binds an ephemeral port, confusing), `port=99999` / `port=-1` wrap through
`htons((uint16_t)port)` to an unrelated port.  Both now validate
`1 <= p <= 65535` and fall back to the default (7654 / 7655) with a clear
`invalid port '<x>'` message.  Locked in with
`test_math_live_invalid_port_falls_back_to_default` (covers `abc`, `99999`,
`-1`).

**3. jfr-gz-writer `parse_option` / `compress=` matched keys mid-string.**
`parse_option` located a key with bare `strstr(options, key)`, so a key
embedded in another option's *value* (e.g. the path `output=/tmp/level=3/x`)
would make `level=` misfire.  Rewrote `parse_option` to match the key only at
a comma-token boundary, and replaced the `compress=zstdmax|zstd|gz9|gz`
`strstr` ladder with a boundary-aware `has_token(key, value)` that requires the
full `key=value` token.  (`compress=gz9` no longer relies on if/else ordering
to avoid matching the `gz` branch.)

Verification: targeted tests pass (thread-namer 5/5, thread-hider 7/7,
tty-hijack 12/12, math-live invalid-port, jfr-gz-writer 6/6 + `make test`),
`make format-check` PASS (56 files), `make tidy` PASS (40 translation units),
full suite green.
