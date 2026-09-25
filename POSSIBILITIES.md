# POSSIBILITIES.md — patchable HotSpot vtable classes

> Generated from SapMachine 25 aarch64. Slot numbers are version-specific.
> Use `python3 hotpatch/dump_vtable.py $LIBJVM <ClassName>` to verify.
> Working experiments live in `experiments/`.

## How to read this file

- **Slot** — 0-based index relative to the vptr base (skip offset-to-top and RTTI header).
- **Usefulness** — ⭐ (curiosity) to ⭐⭐⭐⭐⭐ (JVM-wide observable impact).
- **Risk** — `crash` / `medium` / `safe`.
- **Tried** — ✅ if a working experiment exists in `experiments/`.
- Use `hp::VtablePatch` for shared vtables, `hp::InstanceVtablePatch` for per-object patches.

---

## Class summary table

| Class | Category | Usefulness | Tried | Notes |
|-------|----------|------------|-------|-------|
| `C2Compiler` | 🎓 Educational | ⭐⭐⭐⭐⭐ | ✅ | Single choke-point for all tier-4 JIT compilation decisions |
| `HeapDumpDCmd` | 🎉 Fun | ⭐⭐⭐⭐ | ✅ | Intercepts every `jcmd GC.heap_dump` request |
| `AsyncExceptionHandshake` | 🤯 Crazy | ⭐⭐⭐⭐ | ✅ | Suppresses async exception delivery (ThreadDeath, OOM) |
| `VM_Operation` | 🎓 Educational | ⭐⭐⭐⭐ | — | Base of all safepoint ops; timing + names observed by safepoint-logger |
| `G1CollectedHeap` | 🎉 Fun | ⭐⭐⭐⭐⭐ | — | `collect()` ← gc-toggle; `used()`/`capacity()` ← monitors |
| `JavaThread` | 🎓 Educational | ⭐⭐⭐⭐ | — | `name()` ← thread-namer; `is_hidden()` ← thread-hider |
| `defaultStream` | 🎉 Fun | ⭐⭐⭐ | — | `write()` ← tty-hijack |
| `YoungGCTracer` | 🎓 Educational | ⭐⭐⭐ | — | GC event reporting; intercept JFR/JMX GC metrics |
| `ThreadDumpDCmd` | 🎉 Fun | ⭐⭐⭐⭐ | ✅ | Intercepts `jcmd Thread.print` ← attach-audit (audits `Thread.print`) |
| `VM_ThreadDump` | 🎓 Educational | ⭐⭐⭐⭐ | ✅ | Intercepts all `ThreadMXBean.dumpAllThreads()` and `jcmd Thread.print` at VM-op level |
| `G1EdenPool` | 🎉 Fun | ⭐⭐⭐⭐ | ✅ | Fakes Eden space memory stats reported via JMX |
| `JfrEventThrottler` | 🎓 Educational | ⭐⭐⭐⭐ | ✅ | Controls JFR adaptive sampling window parameters per event type |
| `SuspendThreadHandshake` | 🤯 Crazy | ⭐⭐⭐ | ✅ | `do_thread()` ← suspend-immunity |
| `AbstractCompiler` | 🎓 Educational | ⭐⭐⭐ | — | Shared base for C2/JVMCI; `is_intrinsic_supported()` |
| `HandshakeOperation` | 🤯 Crazy | ⭐⭐⭐⭐ | — | Base of all per-thread async ops |
| `InstanceKlass` | 🎓 Educational | ⭐⭐⭐ | — | Class verification, initialization, field layout |
| `outputStream` | 🎉 Fun | ⭐⭐⭐ | — | Base of all JVM output; patch to redirect/suppress logs |
| `G1FullGCTracer` | 🤯 Crazy | ⭐⭐ | — | Full GC event data; feed garbage metrics to JFR |
| `ThreadDumpToFileDCmd` | 🎉 Fun | ⭐⭐⭐ | — | `jcmd Thread.dump_to_file` — redirect output |
| `SystemGCDCmd` | 🤯 Crazy | ⭐⭐⭐ | ✅ | `execute()` ← explicit-gc-rate-limiter (rate-limits `jcmd GC.run`) |
| `CompileQueueDCmd` | 🎓 Educational | ⭐⭐ | — | Dump the JIT compile queue on demand |
| `UnsafeAccessErrorHandshake` | 🤯 Crazy | ⭐⭐⭐ | — | Suppress SIGSEGV delivery to threads |
| `VM_HeapDumper` | 🎉 Fun | ⭐⭐⭐ | — | VM-op that actually writes HPROF; `doit()` intercepts content |

---

## 🎓 Educational — teaches JVM internals

These patches expose internal JVM decision points and make invisible machinery observable.

---

### `C2Compiler` (`__ZTV10C2Compiler`) ✅

**What this class does:** `C2Compiler` is HotSpot's optimising JIT compiler (tier 4). It inherits from `AbstractCompiler` and implements `compile_method()` as the single dispatch point for every method the JVM decides to compile with full optimization. On SapMachine 25, one `C2Compiler` instance is shared across all `CompilerThread`s; they all call through the same vtable.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `C2Compiler::name()` | Returns the string `"C2"` used in logs, JFR events, and `jcmd` output. | Make the JIT appear to be named something else; useful for testing tooling. | ⭐ | safe |
| 1 | `C2Compiler::is_intrinsic_supported(methodHandle)` | Returns `true` if C2 has a hand-written assembly intrinsic for the method (e.g., `Math.sqrt`, `String.equals`, `System.arraycopy`). Called at compilation time to decide whether to inline the intrinsic or compile the Java body. | Force specific intrinsics on or off; measure the performance gap between intrinsic and interpreted path. **← implemented in `experiments/intrinsic-killer/`** (veto-all demo: `Math.sqrt` 0.6 → 134 ns/op) | ⭐⭐⭐ | medium |
| 3 | `C2Compiler::initialize()` | Called once at JVM startup to set up C2 compiler infrastructure: phase tables, register allocator, intrinsic lists. If this returns early, C2 never becomes available and the JVM falls back to C1. | Selectively disable C2 initialization to force the JVM into C1-only mode without `-XX:TieredStopAtLevel=3`. | ⭐⭐⭐ | medium |
| 4 | `C2Compiler::compile_method(ciEnv*, ciMethod*, int, bool, DirectiveSet*)` | **The single compile choke-point.** Called by every `CompilerThread` for every tier-4 compilation request. `ciEnv` is the compilation context; `ciMethod` is the target; `entry_bci` is the OSR entry point (-1 for normal compilation); `install_code` controls whether compiled code is installed into the code cache. | Log every compilation decision. Block specific methods from being compiled. Inject faults. Measure compilation latency. **← implemented in `experiments/jit-logger/`** | ⭐⭐⭐⭐⭐ | medium |
| 7 | `C2Compiler::print_timers()` | Prints accumulated C2 phase timings (parsing, optimisation, code generation) to the output stream. Called at JVM exit with `-Xbatch` or diagnostic flags. | Capture per-phase compilation timing without recompiling the JVM. | ⭐⭐ | safe |

**Fun angle:** patch `compile_method()` to inject a deliberate pessimisation into every compiled method — e.g., increment a counter before calling the real compiler, then measure how much overhead the counter adds to tier-4 code.
**Useful angle:** log every method name and BCI as it enters C2, giving you a full trace of what the JVM decided was worth optimizing — far cheaper than `-XX:+PrintCompilation` and available at runtime without restart.

#### Demo output (`make test` in `experiments/jit-logger/`)
```
=== jit-logger: C2Compiler::compile_method vtable patch ===
[hotpatch] VtablePatch: applied __ZTV10C2Compiler slot 4 → 0x1006f4b5c (was 0x1066c06ec)
[hotpatch] jit-logger: C2Compiler::compile_method patched at slot 4
JIT Logger Demo — warming up methods to trigger C2 compilation
[hotpatch] #1  bci=4  install=yes
[hotpatch] #2  bci=-1  install=yes
[hotpatch] #3  bci=-1  install=yes
sumLoop result: 499500
[hotpatch] #4  bci=-1  install=yes
fib(20) = 6765
Done — check [jit-logger] lines above for compilations
[hotpatch] jit-logger: 4 compilations observed; patch reverted
```

---

### `VM_Operation` (`__ZTV12VM_Operation`)

**What this class does:** Abstract base class for all safepoint-based VM operations. Every GC cycle, thread dump, heap inspection, class redefinition, and deoptimization is a `VM_Operation` subclass submitted to the `VMThread`. The `VMThread` calls `evaluate()` which calls `doit()` at safepoint. There are ~60 concrete subclasses in HotSpot.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 1 | `VM_Operation::doit_prologue()` | Called on the requesting thread *before* the VMThread takes control. If it returns `false`, the operation is cancelled before any safepoint. | Cancel any VM operation class-wide before it begins. Log op submission with caller context. | ⭐⭐⭐⭐ | safe |
| 2 | `VM_Operation::doit_epilogue()` | Called after the operation completes; used for cleanup and notifying waiting threads. | Measure op latency (paired with prologue timestamp). | ⭐⭐⭐ | safe |
| 6 | `VM_Operation::evaluate_at_safepoint() const` | Returns `true` for almost all ops. The few that return `false` run outside a safepoint. | Force all ops to run outside safepoints — causes immediate JVM instability but demonstrates what safepoints actually protect. | ⭐ | crash |
| 8 | `VM_Operation::name() const` | Returns the op's human-readable name. Logged by the VMThread and used in crash reports. **← observed by safepoint-logger (per-op name + duration)** | Change how ops appear in JFR, crash reports, and `jcmd`. | ⭐⭐⭐⭐⭐ | safe |
| 9 | `VM_Operation::cause() const` | Returns the `GCCause::Cause` enum value for GC operations; used by GC metrics and JFR events. | Spy on why GC was triggered without instrumenting application code. | ⭐⭐⭐ | safe |

**Fun angle:** patch `name()` on `VM_G1CollectForAllocation` to return `"FakeGC"` — every monitoring tool, JFR recording, and crash report will show a GC type that doesn't exist.
**Useful angle:** patch `doit_prologue()` to timestamp and record op submissions, giving you a safepoint timeline without enabling `-Xlog:safepoint`.

---

### `JavaThread` (`__ZTV10JavaThread`)

**What this class does:** Represents a Java application thread. Each `java.lang.Thread` has a corresponding `JavaThread` C++ object. `JavaThread` inherits from `Thread` which has ~35 virtual methods covering identity checks, lifecycle hooks, diagnostic output, and visibility. Per-instance patching via `hp::InstanceVtablePatch` lets you affect individual threads.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 3 | `JavaThread::run()` | Entry point called by the OS thread after JVM thread setup. Calls `thread_main_inner()` which invokes the Java `run()` method. | Intercept thread startup; inject per-thread initialization or prevent specific threads from starting. | ⭐⭐⭐ | crash |
| 7 | `JavaThread::is_Java_thread() const` | Returns `true` always. Used throughout the JVM to distinguish Java threads from VM/compiler/GC threads. | Return `false` to hide a thread from all Java-thread-specific code paths. | ⭐⭐ | crash |
| 10 | `Thread::is_hidden_from_external_view() const` | Returns `false` normally. When `true`, the thread is invisible to JVMTI `GetAllThreads`, jstack, `jcmd Thread.print`, and JConsole. **← already used by thread-hider** | Hide specific threads from all diagnostic tooling. | ⭐⭐⭐⭐⭐ | safe |
| 22 | `JavaThread::name() const` | Returns the thread's name as a C string. Called by JVMTI, JFR, jstack, JConsole, and `Thread.getAllStackTraces()`. **← already used by thread-namer** | Return a custom name per-thread without touching Java-side `Thread.setName()`. | ⭐⭐⭐⭐ | safe |
| 26 | `JavaThread::print_on(outputStream*)` | Prints the full thread state (name, priority, state, stack top) during thread dumps and crash reports. | Inject extra information into thread dumps; redact sensitive thread names in production crashes. | ⭐⭐⭐ | safe |

**Fun angle:** patch `is_Java_thread()` on a background thread to return `false` — it vanishes from GC root scanning, thread dumps, and JVMTI. A ghost thread.
**Useful angle:** patch `print_on()` to append application-level context (request ID, user ID) to every thread dump line without modifying application code.

---

### `YoungGCTracer` (`__ZTV13YoungGCTracer`)

**What this class does:** Records JFR events and GC log data for young-generation GC cycles. `report_gc_start_impl()` fires when a young GC begins; `report_gc_end_impl()` fires when it completes with timing partitions. `G1YoungGCTracer` (a subclass) adds G1-specific region stats. This is the bridge between the GC runtime and JFR/logging.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `GCTracer::report_gc_start_impl(GCCause, timestamp)` | Fires the JFR `GarbageCollection` start event; records the GC cause and start time. | Intercept every young GC start with exact timestamp and cause — a lightweight GC profiler. | ⭐⭐⭐⭐ | safe |
| 1 | `YoungGCTracer::report_gc_end_impl(timestamp, TimePartitions*)` | Records per-phase GC timings (root scanning, evacuation, reference processing) and fires the JFR end events. `TimePartitions` contains a breakdown of each GC sub-phase. | Read GC sub-phase data that normally only appears in verbose GC logs; build a custom GC latency histogram. | ⭐⭐⭐⭐ | safe |

**Fun angle:** patch `report_gc_start_impl()` to inject a fake GC cause (`"TuesdayFeeling"`) into all JFR recordings.
**Useful angle:** capture every young GC's `TimePartitions` breakdown to build a phase-level GC latency histogram entirely outside the JVM's logging system.

---

### `VM_ThreadDump` (`__ZTV13VM_ThreadDump`) ✅

**What this class does:** The `VM_Operation` subclass that snapshots every Java thread's stack, monitors, and synchronizers at a global safepoint. This is the exact codepath triggered by `ThreadMXBean.dumpAllThreads()`, `jstack <pid>`, `jcmd Thread.print`, and any JVMTI `GetAllStackTraces` call. `doit()` iterates all `JavaThread`s and populates a `ThreadDumpResult` structure; `doit_prologue()` acquires the needed locks.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `VM_ThreadDump::doit()` | Stops the world, iterates every `JavaThread`, and writes a full `ThreadSnapshot` for each. All jstack / JConsole / JFR thread analysis goes through this. **← implemented in `experiments/thread-dump-spy/`** | Log every thread dump with a timestamp. Suppress the dump. Inject fake thread data before returning. | ⭐⭐⭐⭐ | medium |
| 1 | `VM_ThreadDump::doit_prologue()` | Acquires `Threads_lock` before the safepoint. If it returns `false`, the thread dump is cancelled before any threads are stopped. | Cancel thread dumps selectively — rate-limit jstack calls from noisy external tools. | ⭐⭐⭐ | safe |
| 3 | `VM_ThreadDump::type() const` | Returns the `VMOp_ThreadDump` enum value used in JFR and crash reports. | Make the VMThread log this operation under a different name. | ⭐ | safe |

**Fun angle:** don't call the original — every jstack and JConsole thread dump returns zero threads.
**Useful angle:** add a rate limiter in `doit_prologue()` so external monitoring tools can't trigger frequent stop-the-world thread snapshots.

#### Demo output (`make test` in `experiments/thread-dump-spy/`)
```
=== thread-dump-spy: VM_ThreadDump::doit vtable patch ===
[hotpatch] VtablePatch: applied __ZTV13VM_ThreadDump slot 0 → 0x100f34884 (was 0x107a60610)
[hotpatch] thread-dump-spy: VM_ThreadDump::doit patched at slot 0
[hotpatch] thread-dump-spy: jstack, jcmd Thread.print, and ThreadMXBean.dumpAllThreads all monitored
--- Dump 1: ThreadMXBean.dumpAllThreads ---
[hotpatch] thread-dump-spy: VM_ThreadDump::doit() #1 — thread dump executing at safepoint
[hotpatch] thread-dump-spy: VM_ThreadDump::doit() #1 — snapshot complete
  Got 6 thread info(s)
--- Dump 2: ThreadMXBean.getThreadInfo (all IDs) ---
[hotpatch] thread-dump-spy: VM_ThreadDump::doit() #2 — thread dump executing at safepoint
[hotpatch] thread-dump-spy: VM_ThreadDump::doit() #2 — snapshot complete
  Got 6 thread info(s)
[hotpatch] thread-dump-spy: 2 thread dump(s) observed; patch reverted
```

---

### `JfrEventThrottler` (`__ZTV17JfrEventThrottler`) ✅

**What this class does:** Controls the adaptive sampling rate for JFR throttled events (e.g., `jdk.ObjectAllocationSample`). Inherits from `JfrAdaptiveSampler`, which runs a sliding-window feedback loop: at each window boundary it calls `next_window_params()` to let the subclass decide how many events to allow in the next window. `JfrEventThrottler` stores the configured target rate (e.g., 150 events/sec default for allocation sampling) and uses exponential moving averages to adapt to the observed event population. One throttler instance exists per throttled event type.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 2 | `JfrAdaptiveSampler::initialize()` | Sets up the two sliding windows and seeds initial parameters. | Prevent a specific event type from initializing its throttler — effectively disable it from the start. | ⭐⭐ | medium |
| 3 | `JfrEventThrottler::next_window_params(expired)` | Called at every window rotation. Returns `JfrSamplerParams` specifying `sample_points_per_window`, `window_duration_ms`, and `window_lookback_count`. The expired window's `measured_population_size` tells you how many raw events occurred. **← implemented in `experiments/jfr-throttle-override/`** | Override the rate cap: pin to 1M/1ms to effectively record every event. Or drop to 0 to suppress the event type entirely. Read the measured_population to observe true event rates without recording. | ⭐⭐⭐⭐ | medium |

**Fun angle:** return `sample_points_per_window=0` for `ObjectAllocationSample` — allocation profiling produces zero events even with JFR running.
**Useful angle:** read `measured_population_size` from each expired window to observe the true event occurrence rate before throttling — a lightweight way to measure event frequency without recording everything.

#### Demo output (`make test` in `experiments/jfr-throttle-override/`)
```
=== jfr-throttle-override: JfrEventThrottler::next_window_params vtable patch ===
[hotpatch] VtablePatch: applied __ZTV17JfrEventThrottler slot 3 → 0x100178858 (was 0x10656c194)
[hotpatch] jfr-throttle-override: JfrEventThrottler::next_window_params patched at slot 3
JFR recording started. Running a busy loop for 500ms...
[hotpatch] jfr-throttle-override: window #1  measured_population=0  -> pinning to 1M samples/1ms window
[hotpatch] jfr-throttle-override: window #2  measured_population=0  -> pinning to 1M samples/1ms window
[hotpatch] jfr-throttle-override: window #3  measured_population=0  -> pinning to 1M samples/1ms window
[hotpatch] jfr-throttle-override: window #4  measured_population=0  -> pinning to 1M samples/1ms window
jdk.ExecutionSample events: 41
jdk.ObjectAllocationSample events: 0 (throttled — needs TLAB sampling active)
[hotpatch] jfr-throttle-override: 4 window boundaries intercepted; patch reverted
```

---

## 🎉 Fun — outrageous demos

These patches produce entertaining or surprising observable effects.

---

### `HeapDumpDCmd` (`__ZTV12HeapDumpDCmd`) ✅

**What this class does:** The diagnostic command handler for `jcmd <pid> GC.heap_dump <file>`. Registered by `DCmdFactory` at JVM startup and invoked whenever anyone requests a heap dump via jcmd or attach API. It constructs a `HeapDumper` and calls `dump()`. Note: `HotSpotDiagnosticMXBean.dumpHeap()` bypasses this class entirely via a direct JNI call to `HeapDumper::dump_heap()`.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 1 | `DCmdWithParser::parse(CmdLine*, char, JavaThread*)` | Parses the command-line arguments (filename, `-gz`, `-all`, `-parallel`). | Silently rewrite the requested filename before parsing completes — redirect all dumps to a fixed path. | ⭐⭐⭐ | medium |
| 2 | `HeapDumpDCmd::execute(DCmdSource, JavaThread*)` | Constructs a `HeapDumper`, optionally triggers GC, then writes the HPROF file. This is the entire execution body of the command. | Suppress the dump entirely; write a fake HPROF; redirect to a different path; add encryption. **← implemented in `experiments/heap-dump-policy-guard/` (drop-policy) and `experiments/heap-dumper-sanitizer/` (content-level)** | ⭐⭐⭐⭐ | medium |

**Fun angle:** replace `execute()` with one that writes a valid HPROF containing only one fake object — watching a memory analyser open a 31-byte heap dump is worth it.
**Useful angle:** intercept heap dumps in production to add pre/post hooks: notify a monitoring system, enforce path policies, or compress-and-ship to S3 before the file is closed.

#### Demo output (from the archived `heap-dump-hijack` prototype, now superseded by `heap-dump-policy-guard`)
```
=== heap-dump-hijack: HeapDumpDCmd::execute vtable patch ===
[hotpatch] VtablePatch: applied __ZTV12HeapDumpDCmd slot 2 → 0x104634870 (was 0x10a885cf4)
[hotpatch] heap-dump-hijack: HeapDumpDCmd::execute patched at slot 2
[hotpatch] heap-dump-hijack: all jcmd GC.heap_dump calls will produce fake output
heap-dump-hijack demo
Triggering heap dump via jcmd GC.heap_dump...
PID: 39785
[hotpatch] heap-dump-hijack: intercepted GC.heap_dump request #1
[hotpatch] heap-dump-hijack: wrote fake HPROF header to /tmp/fake_heap.hprof (real dump suppressed)
jcmd output: 39785:
Command executed successfully
fake_heap.hprof exists: true (31 bytes)
should_be_fake_from_jcmd.hprof exists: false
SUCCESS: real dump was suppressed, fake HPROF written
Demo done.
[hotpatch] heap-dump-hijack: 1 dump(s) intercepted; patch reverted
```

---

### `ThreadDumpDCmd` (`__ZTV14ThreadDumpDCmd`) ✅

**What this class does:** Handler for `jcmd <pid> Thread.print`. **Correction to earlier revision of this note:** in JDK 25 it does NOT call `JavaThread::print_on` per thread — it builds a stack-local `VM_PrintThreads` op (carrying the reply `outputStream` at op+0x20) and runs it via `VMThread::execute`; the per-thread text is formatted by static helpers (`Threads::print_on` / `ThreadsSMRSupport`) inside the safepoint. `JavaThread::print_on` (slot 26) is a dead path in a normal JVM lifetime — verified experimentally (patched slot never fired across startup + 2 dumps + shutdown). The reachable virtual choke point is this dcmd's `execute()`.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 2 | `ThreadDumpDCmd::execute(DCmdSource, JavaThread*)` | Builds `VM_PrintThreads` + `VM_FindDeadlocks` ops over the reply stream and executes both. | Intercept every thread dump request (all sources: AttachAPI/MBean/internal); audit + annotate requests; inject fake stack frames; add/remove threads from output; redact sensitive names. **← covered by `experiments/attach-audit/`** (audits `Thread.print` with request source attribution, dump unchanged) | ⭐⭐⭐⭐ | medium |

**Fun angle:** inject a fake thread named `"definitely not a backdoor"` with a fabricated stack trace into every jstack output.
**Useful angle:** filter out internal framework threads from production thread dumps so operators see only application threads.

---

### `defaultStream` (`__ZTV13defaultStream`)

**What this class does:** The JVM's primary diagnostic output stream — the one behind `tty` (the global `outputStream* tty`). All JVM log messages, `-Xlog` output, assertion failures, crash reports, and verbose GC logs go through this stream. There is exactly one instance per process.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `outputStream::write(char*, size_t)` | Base stream write — all JVM diagnostic output eventually calls this. **← already used by tty-hijack** | Intercept, filter, or redirect all JVM log output. | ⭐⭐⭐⭐⭐ | safe |
| 3 | `outputStream::flush()` | Flushes the underlying buffer after each log line. | Suppress flush to batch JVM log output; measure logging overhead. | ⭐⭐ | safe |

**Fun angle:** filter all JVM log lines containing `"GC"` — monitoring tools see a JVM that never garbage-collects.
**Useful angle:** redirect `-Xlog` output to a structured JSON stream for ingestion into Elasticsearch without changing JVM flags.

---

### `SystemGCDCmd` (`__ZTV12SystemGCDCmd`) ✅

**What this class does:** Handler for `jcmd <pid> GC.run`. Calls `Universe::heap()->collect(GCCause::_dcmd_gc_run)`. Unlike `System.gc()`, this bypasses the `DisableExplicitGC` flag and is the preferred operator-facing GC trigger.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 2 | `SystemGCDCmd::execute(DCmdSource, JavaThread*)` | Calls the heap's `collect()` method with `_dcmd_gc_run` cause. | Block operator-triggered GC; rate-limit GC calls; log GC requests with caller PID. **← implemented in `experiments/explicit-gc-rate-limiter/`** (cooldown window: first `jcmd GC.run` runs, repeats inside the window are dropped) | ⭐⭐⭐ | safe |

**Fun angle:** replace `execute()` with one that prints `"GC disabled by policy"` — operators run `jcmd GC.run` and the JVM confidently refuses.
**Useful angle:** add a rate limiter so `jcmd GC.run` can only be called once per minute — prevents GC storms in production.

---

### `G1EdenPool` (`__ZTV10G1EdenPool`) ✅

**What this class does:** The JMX `MemoryPoolMXBean` implementation for G1's Eden space. When any JMX client, APM agent, or `ManagementFactory.getMemoryPoolMXBeans()` call reads memory pool usage, it calls `get_memory_usage()` on each pool object — which hits this vtable slot for G1 Eden. The returned `MemoryUsage` struct (init, used, committed, max) is what gets reported to Grafana, JConsole, and every other monitoring tool that reads heap memory.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 4 | `G1EdenPool::get_memory_usage()` | Returns the current Eden space init/used/committed/max values as a `MemoryUsage` struct by value. Called whenever any JMX consumer reads memory pool stats. **← implemented in `experiments/memory-pool-faker/`** | Divide reported values by any factor; return zero; report a fixed value. Any JMX-based monitoring tool is deceived instantly. | ⭐⭐⭐⭐ | safe |
| 5 | `G1EdenPool::used_in_bytes()` | Returns the Eden space used bytes. Called more frequently than `get_memory_usage()` for quick used-bytes queries. | Report a fake used-bytes figure to memory pressure calculations. | ⭐⭐⭐ | medium |

**Fun angle:** return `used=max_size` always — every monitoring tool screams Eden is 100% full; GC storms follow as operators intervene.
**Useful angle:** call the original then apply a correction factor — useful for testing monitoring thresholds and alert rules without generating real memory pressure.

#### Demo output (`make test` in `experiments/memory-pool-faker/`)
```
=== memory-pool-faker: G1EdenPool::get_memory_usage vtable patch ===
[hotpatch] VtablePatch: applied __ZTV10G1EdenPool slot 4 → 0x100b9c884 (was 0x106c564a4)
[hotpatch] memory-pool-faker: G1EdenPool::get_memory_usage patched at slot 4
Pool                              Init(KB)    Used(KB)  Committed(KB)
----------------------------------------------------------------------
CodeHeap 'non-nmethods'               2496        1182        2496
Metaspace                                0         735         896
[hotpatch] memory-pool-faker: G1 Eden #1 real: init=50331648 used=0 committed=50331648 max=18446...
[hotpatch] memory-pool-faker: G1 Eden #1 faked: used=0 committed=503316 (divided by 100)
G1 Eden Space                        49152           0         491
G1 Old Gen                          737280           0      737280
[hotpatch] memory-pool-faker: 1 get_memory_usage calls intercepted; patch reverted
```

---

These patches interfere with fundamental JVM safety mechanisms.

---

### `AsyncExceptionHandshake` (`__ZTV23AsyncExceptionHandshake`) ✅

**What this class does:** Delivers asynchronous exceptions to a target `JavaThread`. When code calls `Thread.stop()` (Java ≤21), when the JVM injects an `OutOfMemoryError` during GC, or when JVMTI calls `ThrowException` on a thread, a `AsyncExceptionHandshake` is installed on the target thread's handshake list. At the next safepoint, `do_thread()` is called which invokes `JavaThread::handle_async_exception()` to unwind the thread's stack with the given exception. This is the only mechanism by which a thread can receive an exception injected from outside.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `AsyncExceptionHandshake::do_thread(Thread*)` | Calls `JavaThread::handle_async_exception(exception_oop)` on the target thread. This sets `_pending_async_exception` and causes the thread to throw the exception at its next Java call boundary. | Suppress any async exception. The thread continues running as if nothing happened. **← implemented in `experiments/exception-suppressor/`** | ⭐⭐⭐⭐ | medium |
| 5 | `AsyncExceptionHandshake::is_async_exception()` | Returns `true`, distinguishing this handshake from suspend/resume handshakes in the dispatch logic. | Return `false` to confuse the handshake framework into treating an exception handshake as a suspend — likely causes a hang. | ⭐ | crash |

**Fun angle:** swap the exception — replace any injected `OutOfMemoryError` with a `StackOverflowError`. Watch the JVM try to recover from the wrong exception type.
**Useful angle:** in a test harness, suppress `OutOfMemoryError` injection during GC stress tests where you only care about throughput, not OOM handling.

#### Demo output (`make test` in `experiments/exception-suppressor/`)
```
=== exception-suppressor: AsyncExceptionHandshake::do_thread vtable patch ===
[hotpatch] VtablePatch: applied __ZTV23AsyncExceptionHandshake slot 0 → 0x100d38884 (was 0x106ebcc28)
[hotpatch] exception-suppressor: AsyncExceptionHandshake::do_thread patched at slot 0
[hotpatch] exception-suppressor: all async exceptions (ThreadDeath, OOM, JVMTI inject) will be suppressed
exception-suppressor demo
[victim] running — waiting for async exception...
[victim] still alive, iteration 1
[main] interrupting victim (interrupt goes through normal path, not AsyncExceptionHandshake)
[victim] caught InterruptedException — NOT suppressed (interrupt is not async)
[victim] exiting normally
NOTE: Patch is active — any AsyncExceptionHandshake.do_thread() call is intercepted.
      Thread.stop() was removed in Java 25; trigger an OOM or use JVMTI ThrowException
      to exercise the suppression path.
[hotpatch] exception-suppressor: 0 exception(s) suppressed; patch reverted
```

---

### `SuspendThreadHandshake` (`__ZTV22SuspendThreadHandshake`) ✅

**What this class does:** Delivers a thread-suspend request to a `JavaThread` via the handshake mechanism. When `JVMTI SuspendThread` is called, a `SuspendThreadHandshake` is installed and executed at the next safepoint, causing the target thread to enter a spin loop in `JavaThread::java_suspend_self()`. This is what makes debuggers able to pause individual threads without a global safepoint.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `SuspendThreadHandshake::do_thread(Thread*)` | Calls `JavaThread::java_suspend_self()` — puts the thread into a suspension spin loop. The thread stays suspended until `ResumeThread`. | Make threads immune to JVMTI suspension — a debugger that calls `SuspendThread` appears to succeed but the thread never pauses. **← implemented in `experiments/suspend-immunity/`** (per-thread selective drop via `eetop`; requires `can_suspend` capability; verified SapMachine 21/24/25. Port note: JDK ≥ 26 renames the class to `SuspendThreadHandshakeClosure` delegating to `SuspendResumeManager`) | ⭐⭐⭐ | medium |

**Fun angle:** return immediately from `do_thread()` — the thread silently ignores every JVMTI suspend, making it impossible to pause with any debugger or profiler.
**Useful angle:** in latency-sensitive production systems, prevent debugger attachment from accidentally suspending critical real-time threads by filtering suspend requests by thread name.

---

### `UnsafeAccessErrorHandshake` (`__ZTV26UnsafeAccessErrorHandshake`)

**What this class does:** Delivers a SIGSEGV-triggered `NullPointerException` or `ArrayIndexOutOfBoundsException` to a thread that faulted on an unsafe memory access inside compiled code. When a thread segfaults in JIT-compiled code at a known null-check site, the signal handler installs this handshake instead of crashing, which then raises the appropriate Java exception. This is how the JVM turns hardware faults into Java exceptions.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `UnsafeAccessErrorHandshake::do_thread(Thread*)` | Calls `JavaThread::handshake_state()->handle_unsafe_access_error()`, setting a pending exception derived from the fault address and allowing the thread to unwind. | Log the fault address before letting it through — a zero-overhead null-dereference profiler that sees every NPE in compiled code. Suppress it entirely to have the thread continue after a null deref — almost certain corruption. | ⭐⭐⭐ | crash |

**Fun angle:** suppress the exception entirely — a thread that null-dereferences in compiled code continues executing from the instruction after the fault. Chaos ensues within milliseconds.
**Useful angle:** log the fault PC for every NPE in compiled code, giving precise crash telemetry at the hardware level without JVM overhead on the hot path.

---

### `G1CollectedHeap` (selected crazy slots)

**What this class does:** G1 garbage collector heap implementation. Controls allocation, collection cycles, TLAB management, and heap queries. Most of its vtable is observability-safe, but a few slots are deeply dangerous.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 15 | `G1CollectedHeap::is_in(void const*)` | Called millions of times per second by GC write barriers to test if a pointer is inside heap bounds. Fundamental to GC correctness. | Return `false` for everything — write barriers stop recording cross-region references. Heap corrupts silently within a few GC cycles. | ⭐ | crash |
| 23 | `G1CollectedHeap::collect(GCCause::Cause)` | Triggers a garbage collection. **← already used by gc-toggle** | Block or redirect GC triggers. | ⭐⭐⭐⭐⭐ | safe |

**Fun angle:** patch `is_in()` to return `false` for addresses in the old generation only — the GC stops tracking old→young references, causing incorrect collection and silent data corruption within seconds.
**Useful angle:** already done better by `gc-toggle`.

---

## Top 20 contenders

### 🏆 Most useful (legitimate tooling / observability)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `C2Compiler` | `compile_method()` slot 4 | ✅ | Single choke-point for 100% of tier-4 JIT decisions; zero-overhead compilation tracing |
| 2 | `VM_Operation` | `name()` slot 8 | — | Traces every safepoint op class-wide; observed by safepoint-logger |
| 3 | `YoungGCTracer` | `report_gc_end_impl()` slot 1 | — | Full GC sub-phase timing data; build a live GC latency histogram |
| 4 | `JavaThread` | `print_on()` slot 26 | — | Enrich thread dumps with application context without touching application code |
| 5 | `HeapDumpDCmd` | `execute()` slot 2 | ✅ | Pre/post hooks on heap dumps; enforce path/encryption policies in production |
| 6 | `VM_ThreadDump` | `doit_prologue()` slot 1 | — | Rate-limit thread dumps from external tools; cancel stop-the-world snapshots |
| 7 | `JfrEventThrottler` | `next_window_params()` slot 3 | ✅ | Read true pre-throttle event rates from expired window; tune sampling without restart |

### 🎓 Most educational (teaches JVM internals)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `C2Compiler` | `compile_method()` slot 4 | ✅ | Shows the exact decision point where interpreted bytecode becomes native code |
| 2 | `VM_Operation` | `doit_prologue()` slot 1 | — | Shows how the VMThread serialises all safepoint operations through one gate |
| 3 | `UnsafeAccessErrorHandshake` | `do_thread()` slot 0 | — | Reveals how a hardware SIGSEGV becomes a Java NullPointerException |
| 4 | `YoungGCTracer` | `report_gc_start_impl()` slot 0 | — | Shows the exact moment the GC runtime commits to a collection cycle |
| 5 | `VM_ThreadDump` | `doit()` slot 0 | ✅ | Shows that all jstack/JConsole/JFR thread-dump tooling funnels through one VM op |
| 6 | `JfrEventThrottler` | `next_window_params()` slot 3 | ✅ | Exposes JFR's adaptive sampling feedback loop; read true event rates before throttling |
| 7 | `C2Compiler` | `is_intrinsic_supported()` slot 1 | — | Reveals which methods have hand-written assembly paths vs. compiled Java bodies |

### 🎉 Most fun (outrageous demos)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `HeapDumpDCmd` | `execute()` slot 2 | ✅ | `jcmd GC.heap_dump` produces a 31-byte fake file; monitoring tools report success |
| 2 | `G1EdenPool` | `get_memory_usage()` slot 4 | ✅ | JMX reports Eden is 100× smaller than reality; APM/Grafana shows no heap pressure |
| 3 | `ThreadDumpDCmd` | `execute()` slot 2 | — | Inject a ghost thread named `"definitely not a backdoor"` into every jstack |
| 4 | `defaultStream` | `write()` slot 0 | — | Filter all `"GC"` lines from JVM logs; convince APM the heap never moves |
| 5 | `JavaThread` | `name()` slot 22 | — | All threads rename themselves randomly every call; jstack shows a zoo of animals |
| 6 | `SystemGCDCmd` | `execute()` slot 2 | — | `jcmd GC.run` prints `"GC disabled by policy"` and silently does nothing |

### 🤯 Crazy bat shit (you probably shouldn't but…)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `AsyncExceptionHandshake` | `do_thread()` slot 0 | ✅ | Threads become immune to OOM injection and JVMTI-injected exceptions |
| 2 | `SuspendThreadHandshake` | `do_thread()` slot 0 | — | Threads silently ignore every JVMTI suspend — invisible to all debuggers and profilers |
| 3 | `UnsafeAccessErrorHandshake` | `do_thread()` slot 0 | — | Suppress SIGSEGV-derived NPEs in compiled code — thread continues after null deref |
| 4 | `C2Compiler` | `initialize()` slot 3 | — | Return early at startup — JVM silently drops to C1-only without any flag |
| 5 | `G1CollectedHeap` | `is_in(void*)` slot 15 | — | Return `false` for everything — GC write barriers break; heap corrupts within seconds |

---

## New contender ideas (2026-09)

These are deliberately filtered through the repo rules in `AGENTS.md`: no
bytecode rewriting, no debugger APIs, no hard-coded struct offsets, and no
deliberate heap corruption. The goal here is **fun demos with legitimate
observability / control angles**.

### 1. `ThreadDumpToFileDCmd::execute` — thread-dump path rewriter

**Technique:** `hp::VtablePatch` on the diagnostic-command vtable slot for
`jcmd Thread.dump_to_file`.

**Fun angle:** every operator request for
`jcmd <pid> Thread.dump_to_file /tmp/threads.txt` silently lands in
`/tmp/definitely-not-suspicious-threads.txt` with a banner prepended.

**Useful angle:** enforce a path policy for support bundles:
- redirect all dumps into a safe directory
- reject world-readable output locations
- auto-prefix filenames with timestamp / pid / service name

**Why it fits this repo:** modeled on the attach-audit pattern (attach-audit’s X-macro command
table), but for the file-producing thread-dump path. No
bytecode changes, no JVMTI debugger APIs, no Java allocation in the hot path.

**Good demo assertion:** requested filename does not appear, policy filename
does appear, `jcmd` still reports success.

---

### 2. `HeapDumpDCmd::execute` — heap-dump policy guard

**Technique:** same choke point as `experiments/heap-dump-policy-guard`, but instead of always
faking output, call the original only when the request satisfies a policy.

**Fun angle:** only allow heap dumps whose filename contains a secret word like
`please`; everything else returns a cheerful fake success.

**Useful angle:** production safety rail:
- block dumps larger than a configured threshold estimate
- require dumps to target an encrypted or approved directory
- rate-limit repeated `GC.heap_dump` calls

**Why it matters:** this turns a prank into a real control-plane guardrail.
Heap dumps are operationally expensive and often contain secrets.

**Good demo assertion:** first dump blocked, second allowed, only the approved
path produces a real `.hprof`.

---

### 3. `SystemGCDCmd::execute` — token-bucket explicit-GC limiter

**Technique:** extend `experiments/explicit-gc-rate-limiter` with a token bucket
(rate), per-source identity, and selective forward-to-original behavior.

**Fun angle:** the first `jcmd GC.run` works, the next ten say success but do
nothing — operators think the JVM is obeying while it politely ignores them.

**Useful angle:** protect latency-sensitive services from support-script GC
storms without needing JVM startup flags.

**Implementation shape:**
- pre-allocated atomic counter / next-allowed timestamp
- no JNI allocation in the replacement
- log accepted vs rejected requests to stderr

**Good demo assertion:** collection count increases once, then remains flat for
subsequent requests inside the cooldown window.

---

### 4. `VM_ThreadDump::doit_prologue()` — thread-dump rate limiter at VM-op level

**Technique:** `hp::VtablePatch` on the actual VM operation behind stop-the-world
thread dumps.

**Fun angle:** `jcmd Thread.print` sometimes returns instantly with a fake
"already collecting diagnostics" style message because the VM-op gate refuses
to proceed.

**Useful angle:** this is broader than the dcmd-level hook because it can guard
multiple callers that converge on the same VM operation, not just one command
surface. It is a better "protect the JVM from dump spam" choke point.

**Why interesting:** pairs nicely with `attach-audit`:
- dcmd hook = who requested the dump
- VM-op hook = whether the expensive safepoint operation is allowed

**Caution:** document exact coverage carefully because not every stack dump path
necessarily uses the same VM-op on every JDK.

---

### 5. `defaultStream::write` — structured JVM log bridge

**Technique:** per-instance or shared-vtable patch of the global `tty`
`defaultStream`, building on `tty-hijack`.

**Fun angle:** every HotSpot log line gets rewritten with an emoji prefix based
on content (`🧹` for GC, `🧵` for threads, `⚙️` for JIT).

**Useful angle:** emit newline-delimited JSON to a file or socket-friendly
buffer so JVM-native logs become machine-parseable without changing `-Xlog`
flags or application code.

**Why useful:** many real-world support environments cannot restart the JVM with
new logging config. A load-time agent that upgrades the log sink is genuinely
handy.

**Good demo assertion:** original stderr line still visible in transformed form;
JSON sink contains the same event count.

---

### 6. `JavaThread::name()` / `is_hidden_from_external_view()` — dynamic thread personas

**Technique:** `hp::InstanceVtablePatch` on selected `JavaThread` objects,
building on `thread-namer` and `thread-hider`.

**Fun angle:** one thread becomes a rotating cast of fake identities only in
external views (`jstack`, serviceability tools), while the Java-level
`Thread.getName()` stays stable or follows separately.

**Useful angle:** hide or relabel noisy framework threads during diagnostics so
operators see a cleaner, task-oriented thread list:
- `reactor-http-epoll-*` -> `ingress-io`
- internal pool names -> business labels

**Why this is a nice repo fit:** it shows the distinction between Java-visible
state and VM serviceability views very clearly.

**Good demo assertion:** `Thread.getName()` prints one value while an external
thread listing shows another, for only the chosen thread.

---

### 7. `C2Compiler::compile_method()` — compile firewall / allowlist

**Technique:** `hp::VtablePatch` at the same C2 choke point as `jit-logger`, but
with a small allow/deny decision based on method/class names already resolved by
the VM.

**Fun angle:** only methods whose names contain `Fast` are allowed to reach C2;
everything else stays at lower tiers.

**Useful angle:** targeted mitigation for JIT regressions without global
`-XX:CompileCommand` flags or a JVM restart:
- denylist one hot broken method
- allowlist only a benchmark package
- record what would have compiled before dropping it

**Why this is different from `jit-suppressor`:** `jit-suppressor` acts via
`Method*` mutability / compile suppression state. This idea is a pure vtable
decision point at the compiler entry itself.

**Good demo assertion:** one method reaches C2, one method remains slower / not
compiled at tier 4, and the agent logs both decisions.

---

### 8. `C2Compiler::print_timers()` — on-exit compilation phase report siphon

**Technique:** vtable patch on a low-frequency diagnostic method that already
formats internal C2 timing state.

**Fun angle:** the JVM exits and suddenly prints a dramatic custom epilogue:
`"C2 spent 73% of its life arguing with Escape Analysis"`.

**Useful angle:** capture optimizer phase timing in a machine-readable format at
shutdown without rebuilding HotSpot or scraping human text.

**Why safe:** cold path, naturally diagnostic, easy to revert.

---

### 9. `Method*` surgery on static Java methods — policy wrappers without bytecode changes

**Technique:** patch `_from_interpreted_entry` / `_i2i_entry` for static methods,
which `AGENTS.md` explicitly permits.

**Candidate demos:**
- `java/lang/System.gc` -> no-op or audit wrapper
- `java/lang/Runtime.halt` -> log-and-deny in demo mode
- app-specific static feature-flag getters -> forced values without rewriting

**Fun angle:** `System.gc()` becomes a harmless metrics event while every call
site in the app still believes it invoked the real method.

**Useful angle:** this is the cleanest sanctioned route for static Java chokepoints
that have no vtable surface.

**Why it matters:** it expands the repo beyond C++ virtual dispatch while still
respecting the no-bytecode rule.

---

### 10. `CompileQueue` per-instance vtable patch — queued-compilation auditor

**Technique:** `hp::InstanceVtablePatch` on the C1/C2 `CompileQueue` singletons,
similar in spirit to `jit-suppressor`.

**Fun angle:** print a fake airline-style departure board for methods waiting to
be compiled: `java/lang/String::equals ... now boarding`.

**Useful angle:** observe queue growth and compile backlog in real time without
turning on heavyweight compilation logging. This is operationally useful during
startup or under compiler-thread starvation.

**Good demo assertion:** queue-add events are counted and attributed by tier.

---

## Best next experiments to build

If the goal is maximum value per unit effort, the most attractive next agents
from the list above are:

1. **thread-dump-to-file guard** — same family as already-proven dcmd hooks,
   easy to test end-to-end with file assertions.
2. **heap-dump policy guard** — a practical hardening variant of an existing
   prank demo.
3. **explicit-GC rate limiter** — implemented as `experiments/explicit-gc-rate-limiter`;
   extend with token bucket + per-source identity.
4. **Method* wrapper for `System.gc()`** — opens the sanctioned static-method
   technique track for the repo.
5. **compile firewall** — compelling complement to `jit-logger` and
   `intrinsic-killer`.
