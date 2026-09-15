# native-java-agent-hacks

> **⚠️ WARNING — DO NOT USE IN PRODUCTION**
>
> These agents manipulate undocumented, version-specific JVM internals
> (vtable slots, private symbols, Metaspace fields) that **will crash your JVM**
> if the slot numbers, struct offsets, or symbol names differ from the ones
> verified here. Every offset has been confirmed only on **SapMachine 25 aarch64
> macOS Sequoia**. On any other JVM build, version, OS, or architecture you are
> flying blind. This is research code — not a library, not a framework, not
> production software. If you are not comfortable reading `nm` output, aarch64
> disassembly, and HotSpot source, stop here.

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

## Agents

Platform key: **🍎** = macOS aarch64 (verified) · **🐧** = Linux amd64 (needs porting: replace Mach-O symbol scan + `vm_protect` with ELF/`mprotect` equivalents) · **🔬** = JVMTI-only, more portable but still JDK-version-specific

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

## Understanding the Vtable Slot Numbers

Slot numbers are JVM-version specific. To verify a slot before using it:

```sh
# Find the vtable symbol
nm -U $(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib \
  | grep '__ZTV25VM_G1CollectForAllocation'

# Disassemble the vtable to count slots
lldb -- /path/to/libjvm.dylib
(lldb) image lookup -s '__ZTV25VM_G1CollectForAllocation'
```

See [hotpatch/README.md](hotpatch/README.md) for the full methodology.

---

## License

MIT — see [LICENSE](LICENSE).

The technique ideas draw heavily from [async-profiler](https://github.com/jvm-profiling-tools/async-profiler)
and [meta-agent](https://github.com/parttimenerd/meta-agent).
