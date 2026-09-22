# native-java-agent-hacks

> **⚠️ WARNING — DO NOT USE IN PRODUCTION**
>
> These agents manipulate undocumented JVM internals (vtable slots, private
> symbols, Metaspace fields) that **will crash your JVM** if symbol names,
> struct offsets, or vtable layouts differ from what is expected. Vtable slots
> are now discovered dynamically at load time via demangled symbol scanning
> (no hardcoded slot numbers), but the symbol names themselves are still
> version-specific — a refactored or renamed HotSpot class will break a patch
> silently or fatally. This is research code — not a library, not a framework,
> not production software. If you are not comfortable reading `nm` output,
> aarch64/x86_64 disassembly, and HotSpot source, stop here.

Low-level JVM internals manipulation via JVMTI agents.
Each hack is self-contained in its own directory with a Makefile, a Java demo class, and CI-tested assertions.

**Platform verified on:** Apple Silicon (aarch64) · macOS Sequoia · SapMachine / OpenJDK 25

---

## The Game

These hacks are primarily **fun** — a playground for exploring how deep you can reach into a live JVM without touching bytecode or using the standard instrumentation APIs. Watching `jstack` show threads named `"lanky-narwhal"` or making `Math.random()` tick like a clock is its own reward.

But each hack also has a **real usefulness angle**: some techniques here are exactly what profilers, debuggers, and chaos-engineering tools do under the hood. Part of the game is finding that angle.

### Constraints (what makes it a game)

1. **No bytecode changes.** `RedefineClasses` and `RetransformClasses` are banned. The bytecode stream the JVM loaded must never be altered.
2. **No JVMTI debugger APIs** in new agents (`SetBreakpoint`, `ForceEarlyReturn`, `PopFrame`, etc.). `math-random-override` is kept as a documented counter-example.
3. **Sanctioned techniques only**: vtable patching (`hp::VtablePatch` / `hp::InstanceVtablePatch`), `Method*` entry-point surgery, JNI field access, and Mach-O symbol scanning.
4. **No hard-coded struct offsets** — all field offsets are read at runtime from `gHotSpotVMStructs`.
5. **Every patch must revert on `VMDeath`** — the JVM must exit in an unmodified state.
6. **No deliberate heap corruption** — side effects (OOM from suppressing GC) are acceptable; intentional corruption is not.

See [AGENTS.md](AGENTS.md) for the full rule set.

---

## How the Techniques Work

### 1. vtable patching (`hp::VtablePatch`)

Every C++ class with virtual methods has a *vtable* — a contiguous array of function
pointers in read-only memory. Each instance carries a hidden *vptr* (the first word of
the object) pointing into that array.

```
Object in heap:          vtable in __DATA_CONST:
┌─────────────────┐      ┌────────────────────────┐
│ vptr ──────────────→   │ [0] destructor         │
│ field1          │      │ [1] someVirtualMethod  │
│ field2          │      │ [2] anotherMethod ◄─── patch this
└─────────────────┘      └────────────────────────┘
```

On Apple Silicon, `__DATA_CONST` is patchable via Mach `vm_protect` (the same call
used by the JIT). Patching slot N redirects **all instances** of that class to your
replacement function. The `hotpatch.h` library handles the `vm_protect` dance.

### 2. Per-instance vtable swap (`hp::InstanceVtablePatch`)

To affect only one object without touching the shared vtable, we:
1. `malloc` a private copy of the original vtable
2. Patch the desired slot(s) in the copy
3. Atomically write the copy's address into the object's vptr field

All other instances keep pointing at the original vtable. Reverting swaps the vptr back.

### 3. `Method*` surgery (math-live)

For static Java methods (which have no vtable), we find the HotSpot `Method*` object
in Metaspace via `checked_resolve_jmethod_id`, then overwrite its
`_from_interpreted_entry` and `_i2i_entry` pointers to redirect the interpreter to a
hand-written aarch64 stub in an `mmap(MAP_JIT)` page.

Field offsets are read at agent load time from `gHotSpotVMStructs` — the same
introspection table used by async-profiler — making it version-independent.

### 4. JVMTI breakpoints + `ForceEarlyReturn` (math-random-override)

A simpler but slower technique: set a JVMTI breakpoint at bytecode index 0 of the
target method. The JVM calls your `Breakpoint` callback before executing any bytecode.
Call `ForceEarlyReturnDouble(thread, value)` to short-circuit the method entirely.
Overhead: ~10 µs per call. Only works in interpreted mode.

---

## Framework: hotpatch.h and AgentContext

All `experiments/` agents share a small header-only library in [`hotpatch/`](hotpatch/).

### `hp::VtablePatch` / `hp::InstanceVtablePatch`

Low-level primitives to patch one vtable slot and revert it. Use directly only when you need multi-try logic or dynamic per-call lifecycle (e.g., a per-dump inner patch).

### `hp::AgentContext` (fluent RAII wrapper)

Eliminates JVMTI boilerplate. A typical agent's `Agent_OnLoad` becomes:

```cpp
static hp::AgentContext g_ctx;
static orig_fn_t        g_orig;

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    jint rc = g_ctx.init(vm, options, "my-agent")
        .patch<orig_fn_t>(hp::slots::SOME_SLOT, replacement_fn)
        .natives("LDemo;", kNatives, N)
        .on_death([] { HP_INFO("my-agent: reverted (%llu calls)", g_count.load()); })
        .commit();
    if (rc == JNI_OK)
        g_orig = (orig_fn_t)g_ctx.patches_[0].orig_fn;
    return rc;
}
```

`init()` acquires the JVMTI env and parses the log-level option. `commit()` installs the patches, registers the ClassPrepare listener for `RegisterNatives`, and sets up the VMDeath cleanup. Everything reverts automatically.

> **Note:** `AgentContext` is only compiled when `<jvmti.h>` is included **before** `"hotpatch/hotpatch.h"`.

### `HP_SLOT` — human-readable vtable slot descriptors

Slots are declared at each call site with the `HP_SLOT` macro — no mangled names, no hardcoded numbers:

```cpp
g_ctx.patch_vtable(HP_SLOT(VM_G1CollectForAllocation, doit), replacement_fn);
```

At load time, `find_vtable_slot()` scans the live vtable and resolves the slot by demangled name. Use `HP_SLOT_ARGS(cls, method, arg_types...)` to disambiguate overloads, or `HP_SLOT_IN(lib, cls, method)` for non-`libjvm` targets.

---

## Framework: `hotpatch/`

[`hotpatch/`](hotpatch/) is a single-header C++ library for hot-patching HotSpot JVM internals at runtime — without recompiling the JVM or attaching a debugger. It works on released JVM builds, takes effect immediately at agent load, and reverts cleanly at shutdown.

Key properties: single `#include`, no build system requirement (works with `make`), typed `orig` pointer so hooks can call through without casting, RAII patch management via `AgentContext`.

See [`hotpatch/README.md`](hotpatch/README.md) for the quick-start guide and [`hotpatch/HACKING.md`](hotpatch/HACKING.md) for contributor notes.

---

## Agents

Platform key: **🍎** = macOS aarch64 (verified) · **🐧** = Linux x86_64/aarch64 (vtable patching ported; `mprotect` replaces Mach `vm_protect`) · **🔬** = JVMTI-only, more portable but still JDK-version-specific

| Directory | What it does | Technique | Platform | Fun angle | Useful angle | Risk |
|---|---|---|---|---|---|---|
| [hotpatch/](hotpatch/) | Header-only library used by all agents | Symbol scanning, `vm_protect`, vtable copy-on-write | 🍎 | — | Core primitive for all vtable hacks | — |
| [gc-toggle/](gc-toggle/) | Suppress / resume all G1 GC pauses at runtime | Patch 6 VM-op vtable slots; heap-copy `G1CollectedHeap` vptr | 🍎 | Allocate forever without a single GC log line | Chaos engineering: test OOM handling without `kill -9` | Heap exhaustion → OOM |
| [thread-hider/](thread-hider/) | Hide a Java thread from `jstack`, JConsole, JFR, and all monitoring | Per-object `JavaThread` vptr swap, slot 10 (`is_hidden_from_external_view`) | 🍎 | A ghost thread that no tool can see | Understand how HotSpot enumerates threads internally | Wrong slot → crash |
| [thread-namer/](thread-namer/) | Give every thread a random adjective-noun name on every `name()` call | Per-object `JavaThread` vptr swap, slot 22 (`name()`) | 🍎 | `jstack` output that reads like a nature documentary | Shows the gap between C++ `JavaThread::name()` and `Thread.getName()` | `Thread.getName()` unaffected (reads Java field) |
| [math-random-override/](math-random-override/) | Make `Math.random()` return a deterministic counter | JVMTI breakpoint + `ForceEarlyReturnDouble` | 🍎 🔬 | Deterministic "randomness" — flip a coin 1000× and always get heads | Reference for why the debugger API approach is slow; compare to `math-live` | ~10 µs/call overhead; interpreted mode only |
| [tty-hijack/](tty-hijack/) | Capture all JVM diagnostic / tty output to a gzip file | Heap-copy vptr swap on `defaultStream`, patch `write()` slot | 🍎 | Silently archive every GC log, JIT trace, and safepoint notice | Low-overhead JVM log capture without `-Xlog:file` redirection | Deadlock if hook re-enters tty |
| [tty-hijack/](tty-hijack/) *(JFR variant)* | Emit each JVM tty / `-Xlog` write as a custom JFR event (`me.bechberger.TtyLog`) with structured `level` + `area` + `message` fields | Per-object vptr swap on `_tty`; shared vtable patch on `LogStdoutOutput` + `LogStderrOutput` slot 7; level/area read from `LogDecorations` struct via `LogLevel::_name[]` + `LogTag::_name[]`; drain thread to avoid JNI on JIT compiler threads | 🍎 | Every GC log and JIT trace in JDK Mission Control, queryable with `jfr print --events me.bechberger.TtyLog` | Correlate JVM internal diagnostics with application events in a single JFR recording | `LogDecorations` field offsets are version-specific |
| [npe-stub/](npe-stub/) | Convert `NullPointerException` to a different type, or suppress it | Interpreter stub swap or in-place klass field surgery | 🍎 | Make NPE throw `ArithmeticException` — chaos for anyone reading stack traces | Explore how HotSpot dispatches interpreter exceptions | Interpreter-only; klass bits version-specific |
| [gc-disabler/](gc-disabler/) | Suppress G1 GC permanently (prototype) | `G1CollectedHeap` vptr + `VM_G1CollectForAllocation` vtable | 🍎 | Simpler always-on reference for the gc-toggle technique | See `gc-toggle/` for the version with a runtime Java API | Heap exhaustion; no Java API to re-enable |
| [math-live/](math-live/) | Interactive calculator + live browser UI for live `Method*` patching | `Method*` surgery via `gHotSpotVMStructs`; C++ HTTP server | 🍎 | Toggle `Math.min` → "always 0" live in a browser while the REPL runs | Shows version-independent Method* patching via `gHotSpotVMStructs` | Interpreter-only; ~5 µs/call |
| [clock-skew/](clock-skew/) | Make the JVM clock run faster, slower, or backwards | 16-byte trampoline on `os::javaTimeMillis`/`Nanos` in libjvm `__TEXT` | 🍎 | Watch a 10s timer fire in 1 real second | Deterministic time in integration tests without mocking | Wrong symbol offset → crash |
| [safepoint-logger/](safepoint-logger/) | Log every VM operation with name, duration, and thread | 16-byte trampoline on `VMThread::evaluate_operation()` | 🍎 | Live ticker of every GC pause and deoptimization | Zero-overhead safepoint log without `-Xlog` | Bounce stub must survive VMThread lifecycle |
| [jit-suppressor/](jit-suppressor/) | Prevent named classes or methods from being JIT-compiled | `Method::set_not_compilable()` via JVMTI `GetClassMethods` | 🍎 | Freeze one class in interpreted mode while everything else JITs | Runtime equivalent of `-XX:CompileCommand=exclude`, no restart | Affects all compilation levels |
| [heap-watermark-hooks/](heap-watermark-hooks/) | Register Java callbacks that fire when heap usage crosses a watermark after GC | Vtable patch on `VM_GC_Operation::doit_epilogue` (28 slots across G1/Serial/Parallel/ZGC/Shenandoah); JNI bridge to user-supplied `Runnable`/`Listener` | 🍎 | Watch the JVM call your Java code the moment GC leaves the heap above 80 % | Drop caches, trigger heap dumps, or log heap pressure events without polling or bytecode changes | `fullGcFirst` at ≥ 92 % heap is skipped to avoid OOM |
| [experiments/suspend-immunity/](experiments/suspend-immunity/) | Make a named thread immune to JVMTI `SuspendThread` — debuggers/profilers can no longer pause it | Vtable patch on `SuspendThreadHandshake::do_thread` (slot 0); drop the handshake when the target is the immune thread (matched via `eetop`) | 🍎 | `SuspendThread` returns success but the immune thread never stops its spin loop | Protect latency-critical threads from accidental debugger/profiler suspension in production | Requires `can_suspend` capability to keep the demo honest |
| [experiments/intrinsic-killer/](experiments/intrinsic-killer/) | Veto C2 intrinsics at JIT time — force the portable Java implementation of e.g. `Math.sqrt` | Vtable patch on `C2Compiler::is_intrinsic_supported` (slot 1); single choke point consulted before peak-code compilation | 🍎 | Peak `Math.sqrt` slows from ~0.6 to ~134 ns/op with bit-identical results | Measure the true cost/benefit of hand-written assembly intrinsics without rebuilding the JVM | All CompilationThreads share one instance — veto is process-wide |
| [experiments/thread-dump-annotator/](experiments/thread-dump-annotator/) | Audit every `jcmd Thread.print` request — source (AttachAPI/MBean/internal), custom ctx tag, per-request latency — without touching the dump bytes | Vtable patch on `ThreadDumpDCmd::execute` (slot 2, the only reachable hook: `JavaThread::print_on` is dead code in JDK 25 dump paths); native bridge exposes counters to Java | 🍎 | `jcmd Thread.print` works normally while stderr gets `seq=1 source=AttachAPI ctx=… after N ms` audit lines | Trace who is dumping threads and how often, plus a ctx tag so log scrapers can attribute requests | Only text dumps (`Thread.print`); `Thread.dump_to_file` and `ThreadMXBean` take different paths |
| [experiments/system-gc-guard/](experiments/system-gc-guard/) | Silently block operator-triggered `jcmd GC.run` — jcmd reports success while zero collections run | Vtable patch on `SystemGCDCmd::execute` (slot 2); logs the attempt and never forwards to the GC | 🍎 | `jcmd <pid> GC.run` → "Command executed successfully", GC collection counters unchanged | Prevent GC pauses from well-meaning operators in production without support for `-XX:+DisableExplicitGC` | `System.gc()` bypasses this dcmd entirely (goes via `Universe::heap()->collect`) |
| [experiments/thread-dump-to-file-guard/](experiments/thread-dump-to-file-guard/) | Silently block operator-triggered `jcmd Thread.dump_to_file ...` so no thread dump file is written | Vtable patch on `ThreadDumpToFileDCmd::execute` (slot 2); logs the attempt and never forwards to the file-writing implementation | 🍎 | `jcmd Thread.dump_to_file /tmp/x` reports success while no file appears | Prevent surprise disk writes / leakage of stack traces to ad-hoc files | Only the dcmd path is covered |
| [experiments/heap-dump-policy-guard/](experiments/heap-dump-policy-guard/) | Silently block operator-triggered `jcmd GC.heap_dump ...` so no HPROF is written | Vtable patch on `HeapDumpDCmd::execute` (slot 2); logs the attempt and never forwards to `HeapDumper` | 🍎 | `jcmd GC.heap_dump /tmp/x.hprof` reports success while no file appears | Prevent expensive or sensitive heap dumps without needing JVM startup flags | `HotSpotDiagnosticMXBean.dumpHeap()` may bypass this dcmd |
| [experiments/heap-dump-redactor/](experiments/heap-dump-redactor/) | Replace operator-triggered `jcmd GC.heap_dump ...` with a sanitized placeholder artifact | Vtable patch on `HeapDumpDCmd::execute` (slot 2); suppress the real dump and write a tiny valid HPROF header + redaction note to a fixed path | 🍎 | `jcmd GC.heap_dump /tmp/x.hprof` reports success, `/tmp/x.hprof` never appears, `/tmp/redacted_heap.hprof` contains only a placeholder | Honest MVP for heap-dump sanitization without relying on private parser offsets | Does not redact a real dump stream or preserve the requested path |
| [experiments/gc-cause-logger/](experiments/gc-cause-logger/) | Native starter that bridges GC MXBean names/counts back into Java and prints a compact summary | JVMTI bootstrap + JNI `RegisterNatives`, then native code calls `ManagementFactory.getGarbageCollectorMXBeans()` | 🍎 | Demo prints `GC-SUMMARY collectors=N [...] totalCount=M` and asserts native bridge works | Safe scaffold for future GC observation work without inventing unsupported low-level interception | Reports collector names/counts, not internal HotSpot `GCCause` enums |
| [experiments/oom-notifier/](experiments/oom-notifier/) | Observe thrown `OutOfMemoryError` via legitimate JVMTI exception events and expose a native counter | `JVMTI_EVENT_EXCEPTION` + JNI native getter | 🍎 | Demo allocates to OOM on a small heap, then prints `OOM-NOTIFIER count=1+` | Minimal, policy-compliant OOM observation starter analogous to `npe-stub`’s allowed exception-event use | Observes only; does not alter delivery or recover memory |
| [experiments/redefine-watcher/](experiments/redefine-watcher/) | Policy sentinel that proves an agent is alive and tracks class load/prepare activity while explicitly refusing redefine/retransform tricks | JVMTI `ClassLoad` / `ClassPrepare` + JNI native summary | 🍎 | Demo prints `WATCHER-SUMMARY loaded=X prepared=Y policy=no-redefine` | Honest starter for class-lifecycle exploration that documents the repo’s no-bytecode-change boundary | Not a true redefine watcher by design; repo policy forbids those mechanisms |
| [experiments/explicit-gc-rate-limiter/](experiments/explicit-gc-rate-limiter/) | Suppress repeated operator-triggered explicit GCs inside a cooldown window | Patch `SystemGCDCmd::execute` and track last-run timestamp atomically | 🍎 | First `jcmd GC.run` executes, second is suppressed, third after cooldown runs | Shows policy enforcement on explicit GC pressure without disabling GC globally | Covers `jcmd GC.run`; Java-level `System.gc()` is a separate path |
| [experiments/system-gc-interceptor/](experiments/system-gc-interceptor/) | Intercept Java-level `System.gc()` / `Runtime.gc()` without changing bytecode | `Method*` surgery on `_from_interpreted_entry` / `_i2i_entry` for the two Java methods | 🍎 | `System.gc()` returns normally while GC counters stay flat under `-Xint` | Demonstrates the policy-aligned lower-level path that complements `system-gc-guard`’s operator-facing dcmd hook | Interpreter-only; compiled call sites may bypass the patched entries |
| [experiments/gc-phase-tracer/](experiments/gc-phase-tracer/) | Count and audit a few high-value G1 young/full GC entry points | `G1CollectedHeap` instance-vtable patch + `VM_G1Collect*` shared vtable patch, forwarding to originals | 🍎 | Watch HotSpot’s G1 heap/vm-op hooks light up from one explicit GC and allocation pressure | Minimal low-level starter for future GC phase attribution work | G1-specific and intentionally partial; not a complete GC timeline |
| [experiments/class-init-tracer/](experiments/class-init-tracer/) | Observe class load/prepare activity and expose a native summary to Java | JVMTI `ClassLoad` / `ClassPrepare` + JNI `RegisterNatives` summary bridge | 🍎 | Demo prints `CLASS-INIT-TRACER loaded=X prepared=Y ... mode=observe-only` | Honest class-initialization starter that documents the current no-`<clinit>`-hook boundary | Observes lifecycle events, not true `<clinit>` body latency |
| [experiments/structured-jvm-log-bridge/](experiments/structured-jvm-log-bridge/) | Bridge JVM `tty` / `defaultStream::write` diagnostics back into Java, parsing simple structure when available | `_tty` symbol lookup + per-instance `defaultStream::write` vptr patch + daemon drain thread + JNI callback bridge | 🍎 | Watch GC / compilation diagnostics reappear as Java-visible records in-process | Minimal starter for correlating JVM internal logs with app-side code without bytecode changes | Observes `_tty` output only; many writes remain unstructured on this JVM build |
| [experiments/attach-audit/](experiments/attach-audit/) | Audit a focused set of attach / `jcmd` diagnostic commands without changing their behavior | Shared-vtable patches on selected `DCmd::execute` slots, always forwarding to originals while counting by command/source | 🍎 | Demo shows `Thread.print`, `JFR.start`, and `JFR.stop` still work while native audit counters report all three | Cleaner attach-surface observability than scraping `_tty` output | Current MVP tracks selected DCmds only and does not decode private parser arguments |
| [experiments/heap-dumper-seam-probe/](experiments/heap-dumper-seam-probe/) | Prove the lower `VM_HeapDumper::doit()` VM-op seam fires during a real heap dump | Shared-vtable patch on `VM_HeapDumper::doit()`, forwarding to the original while counting/logging before+after | 🍎 | `jcmd GC.heap_dump /tmp/x.hprof` still writes a real dump while the probe reports `calls=1` | Validates a lower heap-dump seam before attempting dumper-level sanitization | Observe-only for now; does not yet suppress or rewrite the HPROF |
| [experiments/heap-dumper-sanitizer/](experiments/heap-dumper-sanitizer/) | Zero primitive array element bytes in the HPROF stream before they reach disk, while preserving the object graph, strings, and scalar fields | `VtablePatch` on `VM_HeapDumper::doit()` (outer hook) + global `VtablePatch` on `FileWriter::write_buf` (byte-stream hook); per-`FileWriter` HPROF state machine zeros every `PRIM_ARRAY_DUMP` element in-buffer | 🍎 | `jcmd GC.heap_dump` produces a real HPROF; `arraySecretPresent=false`, `ownerPresent=true`, `aliasPresent=true`; dump parses cleanly in hprof-analyzer / Eclipse MAT | True in-stream primitive-array redaction without heap mutation or assembly patching; verified against [hprof-analyzer](https://github.com/parttimenerd/hprof-analyzer) `redact` as reference | Scalar instance fields are not zeroed; `__DATA_CONST` vtable patching requires `vm_protect(RWX)` (fails under locked-down SIP) |
| [experiments/jfr-start-policy-guard/](experiments/jfr-start-policy-guard/) | Refuse operator-triggered `JFR.start` requests | Shared-vtable patch on the concrete JFR.start DCmd vtable, dropping the call before recorder logic runs | 🍎 | `jcmd JFR.start` reports success but no recording is actually started | Enforce a simple JFR perimeter policy without bytecode changes or debugger APIs | Current MVP is deny-all for start and does not yet inspect individual arguments |
| [experiments/jfr-throttle-override/](experiments/jfr-throttle-override/) | Pin JFR event throttler windows to maximum sample count — disabling adaptive rate limiting | Vtable patch on `JfrEventThrottler::next_window_params()` (slot 3); replacement returns `{1_000_000, 1ms}` every window | 🍎 | With a throttled JFR event active, every event fires unthrottled while the original window populations are logged to stderr | Reveals the adaptive-sampler feedback loop; educational baseline before tuning throttling parameters | Replaces the adaptive rate globally — all throttled JFR events in the process |
| [experiments/heap-dump-hijack/](experiments/heap-dump-hijack/) | Replace the real `jcmd GC.heap_dump` dump with a fake HPROF header and return without pausing the JVM | Vtable patch on `HeapDumpDCmd::execute()` (slot 2); writes a synthetic HPROF header to `/tmp/fake_heap.hprof` | 🍎 | `jcmd GC.heap_dump /tmp/real.hprof` returns success; only `/tmp/fake_heap.hprof` (a valid HPROF stub) exists | Demonstrates how a rogue agent can hijack heap-dump output; useful as a negative-control baseline | Fake HPROF is not a complete dump — only the file header is written |
| [experiments/jit-logger/](experiments/jit-logger/) | Log every C2 JIT compilation: class, method, BCI, and install flag | Vtable patch on `C2Compiler::compile_method()` (slot 4); forwards to the original after logging | 🍎 | Watch every tier-4 compilation decision stream to stderr while the app runs normally | Reveals the single vtable slot through which all C2 compilations flow — baseline for future compile-time interventions | C2-only; Graal or C1-only compilations are not captured |
| [experiments/memory-pool-faker/](experiments/memory-pool-faker/) | Make JMX / monitoring tools see near-zero Eden space used | Vtable patch on `G1EdenPool::get_memory_usage()` (slot 4); divides real used/committed by 100 | 🍎 | `MemoryMXBean` / `GarbageCollectorMXBean` / Grafana agent see G1 Eden ≈ 0 while real usage is logged to stderr | Demonstrates JMX pool reporting as a single vtable point; starting point for pool metric injection | G1-only; metrics from GC logs and JFR remain accurate |
| [experiments/thread-dump-spy/](experiments/thread-dump-spy/) | Log every thread dump event (jstack, jcmd, MXBean) with the requesting thread | Vtable patch on `VM_ThreadDump::doit()` (slot 0); forwards to original while emitting a one-line audit record | 🍎 | Every thread dump logs `[thread-dump-spy] seq=N triggered-by=<thread>` to stderr while the dump proceeds normally | Proves that all JDK tooling thread-snapshot paths funnel through one VM-op vtable slot | Observe-only; does not intercept the dump content |
| [experiments/exception-suppressor/](experiments/exception-suppressor/) | Make threads immune to async exception delivery (Thread.stop(), OOM injection, JVMTI AsyncException) | Vtable patch on `AsyncExceptionHandshake::do_thread()` (slot 0); silently drops the handshake | 🍎 | `Thread.stop()` targets a thread; thread keeps running while delivery is logged to stderr | Shows the single vtable slot controlling async exception delivery — counter-example for suspend-immunity | ⚠️ Suppressing OOM exceptions causes threads to hang; suppressing ThreadDeath makes threads un-stoppable |
| [experiments/jfr-gz-writer/](experiments/jfr-gz-writer/) | Compress JFR recordings on-the-fly without writing uncompressed bytes to disk — gzip or zstd, per-chunk, in a background thread | Vtable patch on `JfrSafepointWriteVMOperation::doit` + `JfrSafepointClearVMOperation::doit` (both slot 0); `dup()` chunk fd at safepoint, compress after close | 🍎 | Typical JFR recording shrinks to 20-30% of original size with no uncompressed data ever touching disk | Persistent JFR recording at low storage cost; output is standard `.jfr.gz` / `.jfr.zst`, readable by normal tools | Compresses each chunk independently — per-chunk ratio is the best achievable without cross-chunk state |

---

## Building

**Requirements:** Apple Silicon macOS · SapMachine / OpenJDK 25 · Clang++ C++17 · Maven 3 (math-live only) · Node.js (math-live tests only)

```sh
# Build and test everything
make test

# Build and test one agent
cd gc-toggle && make test

# math-live (interactive demo)
cd math-live && make          # build jar + native agent
cd math-live && make run      # start REPL, open http://localhost:7654 in browser
cd math-live && make test     # Playwright browser tests (requires make run in another terminal)
```

---

## Running the Tests

```sh
# Python test suite (runs all agents, checks output)
pip install pytest
pytest tests/ -v

# Individual agent smoke tests via make
cd hotpatch           && make test
cd gc-toggle          && make test
cd thread-hider       && make test
cd math-random-override && make test
cd tty-hijack         && make test
cd tty-hijack         && make test-jfr   # JFR variant
cd npe-stub           && make test
cd gc-disabler        && make test
cd heap-watermark-hooks && make test
```

---

## How Vtable Slots Are Found

Slot numbers are discovered at agent load time — nothing is hardcoded. The `HP_SLOT(ClassName, methodName)` macro resolves to a `hp::SlotSpec` at compile time (just strings), and `hp::find_vtable_slot()` at runtime:

1. Looks up the vtable symbol (`__ZTV<N>ClassName`) in the loaded `libjvm` image.
2. Walks each slot, calls `dladdr` to get the mangled symbol name, and demangles it.
3. Returns the first slot whose demangled name matches `ClassName::methodName(`.

This means patches survive vtable reorderings between JDK minor versions as long as the class and method names stay the same. If a class is renamed or the method is removed, the patch simply fails at load time with a clear error rather than writing to the wrong slot.

To inspect what slots are present in your `libjvm`:

```sh
# List all virtual methods of a class by scanning its vtable
nm -U $(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib \
  | grep '__ZTV25VM_G1CollectForAllocation'

# Or use c++filt to demangle a specific symbol
echo '__ZN26VM_G1CollectForAllocation4doitEv' | c++filt
```

---

## License

MIT — see [LICENSE](LICENSE).

The technique ideas draw heavily from [async-profiler](https://github.com/jvm-profiling-tools/async-profiler)
and [meta-agent](https://github.com/parttimenerd/meta-agent).
