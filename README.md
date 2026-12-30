# native-java-agent-hacks

> [!CAUTION]
> # EXPERIMENTAL — RESEARCH CODE
>
> These agents monkey-patch **HotSpot internals** (C++ vtable
> slots, private symbols, `Method*` entry points) from a native JVMTI agent.
> They are experiments to explore what could be useful in the JDK.
>
> - A HotSpot change (renamed class, moved vtable slot, different struct
>   layout) can make an agent **silently do nothing or crash the JVM**.
>   Slots and offsets are discovered at load time and the agents try hard to
>   fail safely, but there is no guarantee.
> - Verified only on HotSpot **JDK 25 and the latest GA release**, on
>   **macOS aarch64 and Linux x86_64** (see [Platform support](#platform-support)).
> - No API or compatibility promises; anything may change or disappear.

Low-level JVM internals manipulation via JVMTI agents.
Each hack is self-contained in its own directory with a Makefile, a Java demo class, and CI-tested assertions.

## Download (nightly)

Prebuilt agents for macOS aarch64 and Linux x86_64 are attached to the [`nightly` release](https://github.com/parttimenerd/native-java-agent-hacks/releases/tag/nightly) (currently heap-dumper-sanitizer, tty-capture and gc-toggle). Only one nightly is kept: it is replaced every night.

```sh
xattr -d com.apple.quarantine lib*.dylib   # macOS only
java -agentpath:$PWD/libheap_dumper_sanitizer-aarch64-apple-darwin.dylib -jar app.jar   # then: jcmd <pid> GC.heap_dump /tmp/x.hprof
java -agentpath:$PWD/libtty_compressor-aarch64-apple-darwin.dylib -XX:+PrintCompilation -jar app.jar   # writes log_file_*.gz
```

On Linux use the `-x86_64-linux.so` files.

---

## The Game

The idea is to explore how one can use different hot patching techniques to manipulate the JVM at runtime without touching bytecode or using the standard instrumentation APIs. Each agent is a small experiment in live JVM introspection and manipulation. This is based on the experience of implementing [meta-agent](https://github.com/parttimenerd/meta-agent) (https://mostlynerdless.de/blog/2025/03/11/who-instruments-the-instrumenters-and-has-a-runtime-handler/).

The goal is to implement fun and useful native Java agents using mainly vtable patching, method entry-point surgery, and other low-level techniques.

### Constraints

The game has some rules to keep it interesting and to avoid the obvious "just redefine the bytecode" approach:

1. **No bytecode changes.** `RedefineClasses` and `RetransformClasses` are banned. The bytecode stream the JVM loaded must never be altered.
2. **No JVMTI debugger APIs** 
3. **Sanctioned techniques only**: vtable patching (`hp::VtablePatch` / `hp::InstanceVtablePatch`), `Method*` entry-point surgery, JNI field access, and Mach-O/ELF symbol scanning.
4. **No hard-coded struct offsets** — all field offsets are read at runtime from `gHotSpotVMStructs`.
5. **Every patch must revert on `VMDeath` and agent unload/removal** — the JVM must exit in an unmodified state.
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

On macOS, `__DATA_CONST` is patchable via Mach `vm_protect` (the same call
used by the JIT); on Linux `mprotect` does the same job. Patching slot N redirects **all instances** of that class to your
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

`init()` acquires the JVMTI env and parses the log-level option. `commit()` installs the patches, registers the ClassPrepare listener for `RegisterNatives`, and sets up the VMDeath / unload cleanup. Everything reverts automatically.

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

Platform support per agent: see [Platform support](#platform-support). Columns below: directory, what it does, technique, fun angle, useful angle, risk.

| Directory | What it does | Technique | Fun angle | Useful angle | Risk |
|---|---|---|---|---|---|
| [hotpatch/](hotpatch/) | Header-only library used by all agents | Symbol scanning, `vm_protect`, vtable copy-on-write | — | Core primitive for all vtable hacks | — |
| [gc-toggle/](gc-toggle/) | Suppress / resume all G1 GC pauses at runtime | Patch 6 VM-op vtable slots; heap-copy `G1CollectedHeap` vptr | Allocate forever without a single GC log line | Chaos engineering: test OOM handling without `kill -9` | Heap exhaustion → OOM |
| [thread-hider/](thread-hider/) | Hide a Java thread from `jstack`, JConsole, JFR, and all monitoring | Per-object `JavaThread` vptr swap, slot 10 (`is_hidden_from_external_view`) | A ghost thread that no tool can see | Understand how HotSpot enumerates threads internally | Wrong slot → crash |
| [thread-namer/](thread-namer/) | Give every thread a random adjective-noun name on every `name()` call | Per-object `JavaThread` vptr swap, slot 22 (`name()`) | `jstack` output that reads like a nature documentary | Shows the gap between C++ `JavaThread::name()` and `Thread.getName()` | `Thread.getName()` unaffected (reads Java field) |
| [tty-capture/](tty-capture/) | Capture all JVM diagnostic / tty output to a gzip file | Heap-copy vptr swap on `defaultStream`, patch `write()` slot | Silently archive every GC log, JIT trace, and safepoint notice | Low-overhead JVM log capture without `-Xlog:file` redirection | Deadlock if hook re-enters tty |
| [tty-capture/](tty-capture/) *(JFR variant)* | Emit each JVM tty / `-Xlog` write as a custom JFR event (`me.bechberger.TtyLog`) with structured `level` + `area` + `message` fields | Per-object vptr swap on `_tty`; shared vtable patch on `LogStdoutOutput` + `LogStderrOutput` slot 7; level/area read from `LogDecorations` struct via `LogLevel::_name[]` + `LogTag::_name[]`; drain thread to avoid JNI on JIT compiler threads | Every GC log and JIT trace in JDK Mission Control, queryable with `jfr print --events me.bechberger.TtyLog` | Correlate JVM internal diagnostics with application events in a single JFR recording | `LogDecorations` field offsets are version-specific |
| [npe-stub/](npe-stub/) | Convert `NullPointerException` to a different type, or suppress it | Interpreter stub swap or in-place klass field surgery | Make NPE throw `ArithmeticException` — chaos for anyone reading stack traces | Explore how HotSpot dispatches interpreter exceptions | Interpreter-only; klass bits version-specific |
| [math-live/](math-live/) | Interactive calculator + live browser UI for live `Method*` patching | `Method*` surgery via `gHotSpotVMStructs`; C++ HTTP server | Toggle `Math.min` → "always 0" live in a browser while the REPL runs | Shows version-independent Method* patching via `gHotSpotVMStructs` | Interpreter-only; ~5 µs/call |
| [safepoint-logger/](safepoint-logger/) | Log every VM operation with name, duration, and thread | 16-byte trampoline on `VMThread::evaluate_operation()` | Live ticker of every GC pause and deoptimization | Zero-overhead safepoint log without `-Xlog` | Bounce stub must survive VMThread lifecycle |
| [jit-suppressor/](jit-suppressor/) | Prevent named classes or methods from being JIT-compiled | `Method::set_not_compilable()` via JVMTI `GetClassMethods` | Freeze one class in interpreted mode while everything else JITs | Runtime equivalent of `-XX:CompileCommand=exclude`, no restart | Affects all compilation levels |
| [experiments/heap-watermark-hooks/](experiments/heap-watermark-hooks/) | Register Java callbacks that fire when heap usage crosses a watermark after GC | Vtable patch on `VM_GC_Operation::doit_epilogue` (28 slots across G1/Serial/Parallel/ZGC/Shenandoah); JNI bridge to user-supplied `Runnable`/`Listener` | Watch the JVM call your Java code the moment GC leaves the heap above 80 % | Drop caches, trigger heap dumps, or log heap pressure events without polling or bytecode changes | `fullGcFirst` at ≥ 92 % heap is skipped to avoid OOM |
| [experiments/instruction-hooks/](experiments/instruction-hooks/) | Discover the template interpreter's per-bytecode codelets and attach a hook to **any JVM bytecode** that fires each time it executes; HTTP panel to add/remove print hooks live | Read `TemplateInterpreter::_normal_table`; patch dispatch entries to runtime-generated wrapper codelets (save regs → call C hook → jmp original); embedded loopback HTTP server | Open `localhost:7655`, watch every `iadd` the JVM interprets, toggle a `invokevirtual` trace live in a browser | Bytecode-level interpreter instrumentation without `RedefineClasses` or bytecode edits | Interpreter-only (use `-Xint`); global not per-method |
| [experiments/allocation-tracker/](experiments/allocation-tracker/) | Per-size-bucket histogram of heap allocations by intercepting G1's fast allocation path | `VtablePatch` on `G1CollectedHeap::mem_allocate()` (slot 2); replacement calls original, then atomically bumps bucket + total-bytes counters; histogram printed on VMDeath | Watch exactly where your garbage starts — 8 MB of `byte[]` shows up as a clean size histogram | The only agent on the `mem_allocate` seam; baseline for allocation-rate interventions | G1 fast path only; other GCs' allocation paths differ |
| [experiments/jit-cost/](experiments/jit-cost/) | Profile JIT compilation cost — time every C1 and C2 compile and print a ranked summary at shutdown | `VtablePatch` on `compile_method` for both `Compiler` (C1) and `C2Compiler` vtables; wall-clock timer around the original; top-N table guarded by mutex | Startup/warmup profiler for the compiler itself — find the methods your JVM spends the most time JIT-compiling | Aggregated ranked report rather than per-event stream; complements `experiments/jit-logger` | CompilerThread-only; accounts for the compile, not inlining decisions |
| [experiments/osr-detector/](experiments/osr-detector/) | Find on-stack-replacement (OSR) compilations — the signature of loops that were already hot when the compiler arrived | Same `compile_method` vtable hook as jit-cost; OSR detected by `bci >= 0` argument; entry BCI + method name recorded | A flood of OSR events means a tight loop was never warm-started; surface it before performance regression | Distinguishes OSR from normal compiles at the single compile_method seam | Counts and names OSR; does not expose the OSR nmethod itself |
| [experiments/handshake-watch/](experiments/handshake-watch/) | Count and time all-threads JVM handshakes — the global pauses driven by JFR sampling and JVMTI stack-sampling | `VtablePatch` on `VM_HandshakeAllThreads::doit`; async-signal-safe replacement records `clock_gettime` delta + atomic max; original called unchanged | Shows how many hidden pauses your observability tooling adds — typically 0 without JFR/JVMTI, non-trivial with them | Quantifies the overhead of the sampler itself; baseline before tuning JFR intervals | Counts only; does not capture which closure (GC, JFR, JVMTI) drove the handshake |
| [experiments/metaspace-grow-shrink-watch/](experiments/metaspace-grow-shrink-watch/) | Watch Metaspace threshold decisions after each GC — grow, shrink, or steady — and track the `_capacity_until_GC` trajectory | `hp::InlinePatch` on `MetaspaceGC::compute_new_size()` (static, no vtable) via copy-on-write `vm_remap`; snapshots `_capacity_until_GC` before and after; no allocation on the VMThread | Observe the Metaspace feedback loop live — including when a `_shrink_factor` request forces the threshold down | Diagnose Metaspace OOM triggers and class-unloading pressure without `-Xlog:metaspace` | Inline-patch via `vm_remap`; max-protection RWX required by the remap path |
| [experiments/suspend-immunity/](experiments/suspend-immunity/) | Make a named thread immune to JVMTI `SuspendThread` — debuggers/profilers can no longer pause it | Vtable patch on `SuspendThreadHandshake::do_thread` (slot 0); drop the handshake when the target is the immune thread (matched via `eetop`) | `SuspendThread` returns success but the immune thread never stops its spin loop | Protect latency-critical threads from accidental debugger/profiler suspension in production | Requires `can_suspend` capability to keep the demo honest |
| [experiments/intrinsic-killer/](experiments/intrinsic-killer/) | Veto C2 intrinsics at JIT time — force the portable Java implementation of e.g. `Math.sqrt` | Vtable patch on `C2Compiler::is_intrinsic_supported` (slot 1); single choke point consulted before peak-code compilation | Peak `Math.sqrt` slows from ~0.6 to ~134 ns/op with bit-identical results | Measure the true cost/benefit of hand-written assembly intrinsics without rebuilding the JVM | All CompilationThreads share one instance — veto is process-wide |
| [experiments/dcmd-policy/](experiments/dcmd-policy/) | Unified per-command policy for operator-facing jcmd/attach commands: allow, audit, refuse, or rate-limit | X-macro command table; only configured commands get their `*DCmd::execute` vtable slots patched; per-command policy modes with atomic counters and retry CAS | `system_gc=rate-limit:4000,heap_dump=refuse,...` → first `GC.run` allowed, second blocked; refused `GC.heap_dump` writes no file; audited `Thread.dump_to_file` logs and forwards | One config surface for the expensive attach surface instead of four one-off guard agents | Dcmd path only — Java-level callers (e.g. `System.gc()`) need `system-gc-interceptor` |
| [experiments/system-gc-interceptor/](experiments/system-gc-interceptor/) | Intercept Java-level `System.gc()` / `Runtime.gc()` without changing bytecode | `Method*` surgery on `_from_interpreted_entry` / `_i2i_entry` for the two Java methods | `System.gc()` returns normally while GC counters stay flat under `-Xint` | Demonstrates the policy-aligned lower-level path that complements `dcmd-policy`’s operator-facing angle | Interpreter-only; compiled call sites may bypass the patched entries |
| [experiments/method-call-counter/](experiments/method-call-counter/) | Count calls to arbitrary Java methods — past JIT compile thresholds — without JVMTI breakpoints or bytecode changes | `Method*` surgery on `_from_interpreted_entry` / `_i2i_entry` + per-method counting-forwarder stubs (aarch64 LSE `stadd` / x86_64 `lock inc` + tail call to the original entry) + `set_not_compilable` | `Demo.work2` called 5000× counts exactly 5000 even while its caller is JIT-compiled | The per-method observability primitive system-gc-interceptor hints at, generalized to any method option | aarch64 (ARMv8.1 LSE) and x86_64; native/abstract targets rejected |
| [experiments/structured-jvm-log-bridge/](experiments/structured-jvm-log-bridge/) | Bridge JVM `tty` / `defaultStream::write` diagnostics back into Java, parsing simple structure when available | `_tty` symbol lookup + per-instance `defaultStream::write` vptr patch + daemon drain thread + JNI callback bridge | Watch GC / compilation diagnostics reappear as Java-visible records in-process | Minimal starter for correlating JVM internal logs with app-side code without bytecode changes | Observes `_tty` output only; many writes remain unstructured on this JVM build |
| [experiments/heap-dumper-sanitizer/](experiments/heap-dumper-sanitizer/) | Zero primitive array element bytes in the HPROF stream before they reach disk, while preserving the object graph, strings, and scalar fields; supports `jcmd`, MXBean, gz mode, and `-parallel=N` multi-worker dumps | `VtablePatch` on `HeapDumpDCmd::execute()` + `VM_HeapDumper::doit()` (outer hooks) + global `VtablePatch` on `DumpWriter::flush` (byte-stream hook, pre-compression); per-`DumpWriter` HPROF state machine zeros every `PRIM_ARRAY_DUMP` element in-buffer; post-dump splice of 23-byte `0xDE HPROF-REDACT` marker | `jcmd GC.heap_dump` produces a real HPROF; `arraySecretPresent=false`, `ownerPresent=true`, `aliasPresent=true`; dump parses cleanly in hprof-analyzer / Eclipse MAT | True in-stream primitive-array redaction without heap mutation or assembly patching; verified against [hprof-analyzer](https://github.com/parttimenerd/hprof-analyzer) `check-redacted` | Scalar instance fields are not zeroed; `__DATA_CONST` vtable patching requires `vm_protect(RWX)` (fails under locked-down SIP) |
| [experiments/fork-heap-dumper/](experiments/fork-heap-dumper/) | Every heap dump (`jcmd`, `jmap`, MXBean, OOME) is written by a `fork()`ed copy of the JVM; the app pauses only for the fork | `VtablePatch` on `VM_HeapDumper::doit()`: at the safepoint, `fork()`; the child patches its own copy of the heap vtable (no workers, no GC), runs the original `doit()`, finishes the file and `_exit()`s | Renaissance page-rank, 8 GB heap: pause 428 ms (parallel dump) → 32 ms with THP | Dump a large heap without a long pause | Up to one extra copy of the heap while the child writes (copy-on-write); no GC before the dump; jcmd returns before the file is complete |
| [experiments/jfr-throttle-override/](experiments/jfr-throttle-override/) | Pin JFR event throttler windows to maximum sample count — disabling adaptive rate limiting | Vtable patch on `JfrEventThrottler::next_window_params()` (slot 3); replacement returns `{1_000_000, 1ms}` every window | With a throttled JFR event active, every event fires unthrottled while the original window populations are logged to stderr | Reveals the adaptive-sampler feedback loop; educational baseline before tuning throttling parameters | Replaces the adaptive rate globally — all throttled JFR events in the process |
| [experiments/jit-logger/](experiments/jit-logger/) | Log every C2 JIT compilation: class, method, BCI, and install flag | Vtable patch on `C2Compiler::compile_method()` (slot 4); forwards to the original after logging | Watch every tier-4 compilation decision stream to stderr while the app runs normally | Reveals the single vtable slot through which all C2 compilations flow — baseline for future compile-time interventions | C2-only; Graal or C1-only compilations are not captured |
| [experiments/memory-pool-faker/](experiments/memory-pool-faker/) | Make JMX / monitoring tools see near-zero Eden space used | Vtable patch on `G1EdenPool::get_memory_usage()` (slot 4); divides real used/committed by 100 | `MemoryMXBean` / `GarbageCollectorMXBean` / Grafana agent see G1 Eden ≈ 0 while real usage is logged to stderr | Demonstrates JMX pool reporting as a single vtable point; starting point for pool metric injection | G1-only; metrics from GC logs and JFR remain accurate |
| [experiments/thread-dump-spy/](experiments/thread-dump-spy/) | Log every thread dump event (jstack, jcmd, MXBean) with the requesting thread | Vtable patch on `VM_ThreadDump::doit()` (slot 0); forwards to original while emitting a one-line audit record | Every thread dump logs `[thread-dump-spy] seq=N triggered-by=<thread>` to stderr while the dump proceeds normally | Proves that all JDK tooling thread-snapshot paths funnel through one VM-op vtable slot | Observe-only; does not intercept the dump content |
| [experiments/exception-suppressor/](experiments/exception-suppressor/) | Make threads immune to async exception delivery (Thread.stop(), OOM injection, JVMTI AsyncException) | Vtable patch on `AsyncExceptionHandshake::do_thread()` (slot 0); silently drops the handshake | `Thread.stop()` targets a thread; thread keeps running while delivery is logged to stderr | Shows the single vtable slot controlling async exception delivery — counter-example for suspend-immunity | ⚠️ Suppressing OOM exceptions causes threads to hang; suppressing ThreadDeath makes threads un-stoppable |
| [experiments/jfr-gz-writer/](experiments/jfr-gz-writer/) | Compress JFR recordings on-the-fly without writing uncompressed bytes to disk — gzip or zstd, per-chunk, in a background thread | Vtable patch on `JfrSafepointWriteVMOperation::doit` + `JfrSafepointClearVMOperation::doit` (both slot 0); `dup()` chunk fd at safepoint, compress after close | Typical JFR recording shrinks to 20-30% of original size with no uncompressed data ever touching disk | Persistent JFR recording at low storage cost; output is standard `.jfr.gz` / `.jfr.zst`, readable by normal tools | Compresses each chunk independently — per-chunk ratio is the best achievable without cross-chunk state |

---

## Platform support

**Every agent works on both macOS aarch64 and Linux x86_64**, and CI builds and tests all of them on both platforms.

**Supported JDKs:** HotSpot JDK 25 (LTS) and the latest JDK release (currently 27), OpenJDK / SapMachine. CI builds and tests both on both platforms; other HotSpot versions are unsupported. The full build and test suites pass on macOS aarch64 and Linux x86_64 (Ubuntu 26.04); notes:

| Agent / technique | macOS aarch64 | Linux x86_64 | Notes |
|---|:-:|:-:|---|
| `hotpatch` | ✅ | ✅ | library + unit tests |
| `hello-patch` | ✅ | ✅ | standalone demos |
| `gc-toggle` | ✅ | ✅ | G1 only |
| `thread-hider` | ✅ | ✅ |  |
| `thread-namer` | ✅ | ✅ |  |
| `tty-capture` | ✅ | ✅ | 3 agents; zlib at build time |
| `npe-stub` | ✅ | ✅ | mode 1 needs `-XX:+UseCompactObjectHeaders` on JDK 25 (default from 26); mode 0 needs `-Xint` |
| `interrupt-suppressor` | ✅ | ✅ | `-Xint` for full suppression |
| `safepoint-logger` | ✅ | ✅ |  |
| `jit-suppressor` | ✅ | ✅ |  |
| `experiments/heap-watermark-hooks` | ✅ | ✅ | some VM-op classes absent on 26 (skipped) |
| `experiments/allocation-tracker` | ✅ | ✅ | G1 only |
| `experiments/method-call-counter` | ✅ | ✅ | per-arch counting stubs (aarch64 LSE `stadd`, x86_64 `lock inc`) |
| `experiments/jit-cost` | ✅ | ✅ | needs JIT (no `-Xint`) |
| `experiments/osr-detector` | ✅ | ✅ | needs JIT (no `-Xint`) |
| `experiments/handshake-watch` | ✅ | ✅ |  |
| `experiments/metaspace-grow-shrink-watch` | ✅ | ✅ |  |
| `experiments/suspend-immunity` | ✅ | ✅ |  |
| `experiments/intrinsic-killer` | ✅ | ✅ | C2 only |
| `experiments/exception-suppressor` | ✅ | ✅ |  |
| `experiments/jit-logger` | ✅ | ✅ | C2 only; needs JIT |
| `experiments/thread-dump-spy` | ✅ | ✅ |  |
| `experiments/jfr-throttle-override` | ✅ | ✅ |  |
| `experiments/memory-pool-faker` | ✅ | ✅ | G1 only |
| `experiments/system-gc-interceptor` | ✅ | ✅ | `-Xint` |
| `experiments/dcmd-policy` | ✅ | ✅ |  |
| `experiments/vmstructs-probe` | ✅ | ✅ |  |
| `experiments/structured-jvm-log-bridge` | ✅ | ✅ |  |
| `experiments/heap-dumper-sanitizer` | ✅ | ✅ |  |
| `experiments/jfr-gz-writer` | ✅ | ✅ | needs libzstd at build time (`brew install zstd` on macOS) |
| `experiments/instruction-hooks` | ✅ | ✅ | `-Xint` for full coverage |
| `math-live` | ✅ | ✅ | per-arch stubs; interpreted call sites only (`-Xint` for full coverage) |
| `techniques/* (7 demos)` | ✅ | ✅ | `template-interpreter-patch` needs `-Xint` |

⚠️ = builds and loads but does nothing.

---

## Known limitations

This is research code that patches HotSpot internals. Every agent discovers
symbols, vtable slots and struct offsets at load time and refuses (or
disengages) rather than patching blindly, but the following limits apply.

**Across all agents**

- **HotSpot only, JDK 25 and the latest release.** Other JDK versions and
  non-HotSpot VMs (OpenJ9, GraalVM native images) are unsupported. A new JDK
  can rename, inline or devirtualize the functions an agent hooks; the agent
  then logs what it could not patch and stays inactive for that part.
- **Tested on macOS aarch64 and Linux x86_64 only.** Linux aarch64 is only
  covered by the `hotpatch` library tests, not by the agent suites.
- **Identical code folding (JDK 27+).** The linker merges functions with
  identical machine code (e.g. many empty `doit()` / `doit_prologue()`
  bodies), so a vtable slot can resolve to *another* class's symbol name.
  `hp::find_vtable_slot` matches slots by name and then cannot find them;
  affected classes are skipped (see *How Vtable Slots Are Found*).
- **JIT-compiled callers bypass `Method*` surgery.** Agents that swap
  interpreter entry points (math-live, interrupt-suppressor,
  system-gc-interceptor, npe-stub mode 0, …) only see interpreted call
  sites; their READMEs say when `-Xint` is required.
- **Load at startup.** Most agents must be loaded with `-agentpath`; only
  some support `jcmd <pid> JVMTI.agent_load` (each README says which).
- **Not for production.** Nothing here is supported; a JVM change can make an
  agent refuse to load.

**Per agent**

| Agent | Limitation |
|---|---|
| `heap-dumper-sanitizer` | Redacts primitive-array contents only (incl. `String` data) — scalar fields, references and names stay; one dump at a time; a refused `jcmd GC.heap_dump` prints nothing in `jcmd`, only in the target JVM's log; dumps taken before a dynamic attach are not sanitized |
| `tty-capture` | Only output that goes through HotSpot's `tty` (plus `-Xlog` with `capture_ul`); not `System.out`/`System.err`. `tty_ws` has no authentication or TLS (loopback-only by default). Captured `-Xlog` lines are not column-padded like the console |
| `safepoint-logger` | Thread names are OS-level names (Linux: max 15 chars). On JDK 27 some VM-op classes are skipped because of identical code folding (e.g. `VM_G1PauseRemark`, `VM_FindDeadlocks`) |
| `npe-stub` | Mode 0 needs `-Xint` and only translates faulting NPEs (not `throw new NullPointerException()`); mode 1 needs compact object headers (`-XX:+UseCompactObjectHeaders` on JDK 25); mode 2 is a crash demo |
| `math-live` | Interpreted call sites only (`-Xint` for full coverage); stub pages stay mapped after revert because a thread may still be executing them |
| `method-call-counter` | Overloads: first matching name wins; max 16 targets; native/abstract methods rejected; targets are made non-compilable to keep counts exact |
| `jfr-gz-writer` | Needs libzstd at build and run time, so it is not part of the nightly binaries |
| `gc-toggle`, `allocation-tracker`, `memory-pool-faker` | G1 only (refuse or stay inert under other collectors) |
| `suspend-immunity` | The JDK 28+ fallback slot was never run on a real JDK 28 |
| Timing-based demos (`jfr-throttle-override`, `intrinsic-killer`, `handshake-watch`) | Thresholds tuned on fast machines; very slow CI hosts may need reruns |

## Building

**Requirements:** macOS (aarch64) or Linux (x86_64) · OpenJDK / SapMachine 25 or latest (27) · Clang++ C++17 · Maven 3 (math-live only) · Node.js (math-live tests only)

```sh
# Build and test everything
make test

# Build and test one agent (output lands in <dir>/build/lib<name>.{dylib,so})
cd gc-toggle && make test

# math-live (interactive demo)
cd math-live && make          # build jar + native agent
cd math-live && make run      # start REPL, open http://localhost:7654 in browser
cd math-live && make test     # Playwright browser tests (requires make run in another terminal)
```

## Lint and format

All C++ is checked with clang-format + clang-tidy (LLVM 20) in CI:

```sh
make format-check   # verify formatting (CI gate)
make tidy           # static analysis over all translation units
make format         # auto-fix formatting in place
```

The tools are resolved from `PATH` (CI installs the pinned PyPI wheels
`clang-format==20.1.*` / `clang-tidy==20.1.*`). Homebrew LLVM works too —
override the binaries, e.g.
`make tidy CLANG_TIDY=/opt/homebrew/opt/llvm/bin/clang-tidy`.
`make tidy` requires a hotpatch build first (`make -C hotpatch all`) because
the library test TUs include doctest headers.

---

## Running the Tests

```sh
# Python test suite (runs all agents, checks output)
python3 -m pip install pytest pytest-xdist
python3 -m pytest tests/ -n auto   # parallel: ~80 s instead of ~4 min

# Individual agent smoke tests via make
cd hotpatch           && make test
cd gc-toggle          && make test
cd thread-hider       && make test
cd tty-capture         && make test
cd tty-capture         && make test-jfr   # JFR variant
cd npe-stub           && make test
cd heap-watermark-hooks && make test
# ...
```

---

## How Vtable Slots Are Found

Slot numbers are discovered at agent load time — nothing is hardcoded. The `HP_SLOT(ClassName, methodName)` macro resolves to a `hp::SlotSpec` at compile time (just strings), and `hp::find_vtable_slot()` at runtime:

1. Looks up the vtable symbol (`__ZTV<N>ClassName`) in the loaded `libjvm` image.
2. Walks each slot, calls `dladdr` to get the mangled symbol name, and demangles it.
3. Returns the first slot whose demangled name matches `ClassName::methodName(`.

This means patches survive vtable reorderings between JDK minor versions as long as the class and method names stay the same. If a class is renamed or the method is removed, the patch simply fails at load time with a clear error rather than writing to the wrong slot.

The catch is identical code folding: when the linker merges two functions with identical bodies (common for empty overridesh on JDK 27), `dladdr` reports the surviving symbol, which may belong to a different class. Name matching then fails and the patch is skipped with a log line — safe, but the class goes unobserved. Agents that must find such a slot use a documented fallback (e.g. npe-stub borrows the `doit()` slot index from another `VM_Operation` subclass, since all subclasses share one vtable layout).

To inspect what slots are present in your `libjvm`:

```sh
# List all virtual methods of a class by scanning its vtable
nm -U $(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib \
  | grep '__ZTV25VM_G1CollectForAllocation'

# Or use c++filt to demangle a specific symbol
echo '__ZN26VM_G1CollectForAllocation4doitEv' | c++filt
```

---

## Talks

- *6 Things You Didn't Know Native Java Agents Can Do* (draft, 60 min):
  [live deck](https://parttimenerd.github.io/native-java-agent-hacks/native-agents/),
  source and demo scripts in [docs/talks/native-agents](docs/talks/native-agents).
- *Exploring Ideas with Native Java Agents* (Serviceability Meetup, 5 min):
  [live deck](https://parttimenerd.github.io/native-java-agent-hacks/serviceability-meetup/) ·
  [slides (PDF)](docs/talks/serviceability-meetup/slides.pdf), source and the
  live demo script in [docs/talks/serviceability-meetup](docs/talks/serviceability-meetup).

---

## License

MIT — see [LICENSE](LICENSE).

The technique ideas draw heavily from [async-profiler](https://github.com/jvm-profiling-tools/async-profiler)
and [meta-agent](https://github.com/parttimenerd/meta-agent).
