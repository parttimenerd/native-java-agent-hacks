# Agent task: generate POSSIBILITIES.md

You are working in the repo at `/Users/i560383_1/code/experiments/native-java-agent-hacks`.

## Be thorough

- For **every class**: read the relevant HotSpot source file before writing anything. Don't guess.
- For **every method**: explain in 2–4 sentences what the method does in the JVM lifecycle, why patching it is interesting, and what could go wrong.
- For the **top 5 most promising hacks** (your pick from the Top 20): actually implement them as minimal working agents in new subdirectories (following the pattern of existing agents in this repo), build them with `make`, and run them to verify they work. Document the result in POSSIBILITIES.md under each entry.

## Source code

Full HotSpot source is at `/Users/i560383_1/code/experiments/jdk/src/hotspot/share/`.
Use it to:
- Confirm what each virtual method actually does
- Find the exact C++ class hierarchy (inheritance, overrides)
- Identify which slots are pure virtual and which concrete subclass fills them
- Understand risk (does the method hold a lock? mutate GC state? called under safepoint?)
- Spot interesting overrides not obvious from the symbol name alone

Key directories:
- `runtime/`  — Thread, VMThread, VMOperation, Handshake, Safepoint, os
- `gc/`       — G1, Serial, Shenandoah, Z, Epsilon heap implementations
- `oops/`     — Klass, InstanceKlass, Method, ObjArrayKlass
- `services/` — MemoryPool, DiagnosticCommand (DCmd), JMX
- `jfr/`      — JFR recorder, sampler, event throttler
- `compiler/` — AbstractCompiler, C2Compiler, CompilerThread
- `prims/`    — JVMTI, JNI
- `logging/`  — outputStream, defaultStream, fileStream

When in doubt about what a vtable slot does, grep the source:
```sh
grep -rn "virtual.*methodName" /Users/i560383_1/code/experiments/jdk/src/hotspot/share/
```

## Tool you have

```sh
LIBJVM=/Users/i560383_1/.sdkman/candidates/java/25-sapmchn/lib/server/libjvm.dylib

# Dump all slots of a class (plain name or mangled symbol)
python3 hotpatch/dump_vtable.py $LIBJVM <ClassName> [N_SLOTS]

# Search for classes by substring
python3 hotpatch/dump_vtable.py --search $LIBJVM <substring>
```

## Existing agent structure to follow

Look at an existing agent (e.g. `thread-namer/`) to understand the pattern:
- `<name>.cpp` — the agent source, includes `../hotpatch/hotpatch.h`
- `Makefile` — includes `../common.mk`, builds a `.dylib`, has `test` target
- Uses `hp::VtablePatch` or `hp::InstanceVtablePatch` from `hotpatch.h`
- Test target runs: `java -agentpath:$(CURDIR)/lib<name>.dylib ...`

Common Makefile pattern:
```makefile
include ../common.mk
TARGETS = lib<name>.dylib
all: $(TARGETS) Demo.class
lib<name>.dylib: <name>.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
Demo.class: Demo.java
	javac Demo.java
test: lib<name>.dylib Demo.class
	java -agentpath:$(CURDIR)/lib<name>.dylib -cp . Demo 2>&1
check: test
	@echo "PASS: <name>"
clean:
	rm -f $(TARGETS) Demo.class
```

## Categories to cover (run --search for each, then dump interesting ones)

| Search term | What to find |
|---|---|
| `VM_` | All VM operations (safepoint ops — GC, deopt, thread dump, heap walk, …) |
| `Thread` | JavaThread, VMThread, CompilerThread, WatcherThread, … |
| `Heap` | G1CollectedHeap, SerialHeap, ShenandoahHeap, EpsilonHeap, ZCollectedHeap |
| `GCTracer` | YoungGCTracer, OldGCTracer, G1FullGCTracer |
| `GCTimer` | STWGCTimer, ConcurrentGCTimer |
| `Stream` | outputStream, defaultStream, fileStream, bufferedStream, xmlTextStream |
| `Klass` | InstanceKlass, ArrayKlass, ObjArrayKlass, TypeArrayKlass |
| `MemoryPool` | All JMX memory pool implementations |
| `DCmd` | Diagnostic commands (heap dump, thread dump, compiler directives, …) |
| `Handshake` | HandshakeOperation, SuspendThreadHandshake, AsyncExceptionHandshake |
| `Compiler` | C2Compiler, JVMCICompiler, AbstractCompiler |
| `BarrierSet` | G1BarrierSet, CardTableBarrierSet, ShenandoahBarrierSet, ZBarrierSet |
| `Jfr` | JFR recorder, sampler, event throttler |

## POSSIBILITIES.md format

```markdown
# POSSIBILITIES.md — patchable HotSpot vtable classes

> Generated from SapMachine 25 aarch64.  Slot numbers are version-specific.
> Use `python3 hotpatch/dump_vtable.py $LIBJVM <ClassName>` to verify.

## How to read this file
- **Slot** — 0-based index relative to the vptr base (skip offset-to-top and RTTI header).
- **Usefulness** — ⭐ (curiosity only) to ⭐⭐⭐⭐⭐ (JVM-wide observable impact).
- **Risk** — `crash` / `medium` / `safe`.
- **Tried** — ✅ if a working agent was built and tested for this entry.
- Use `hp::VtablePatch` for shared vtables, `hp::InstanceVtablePatch` for per-object.

---

## Class summary table

| Class | Category | Usefulness | Tried | Notes |
|-------|----------|------------|-------|-------|
| `VM_GC_Operation` | VM ops | ⭐⭐⭐⭐⭐ | | base of all GC safepoint ops |
| … | … | … | … | … |

---

## <Category name>

### `ClassName` (`__ZTV<N>ClassName`)

**What this class does:** 2–3 sentences explaining the class's role in the JVM, when instances are created, and what lifecycle they participate in.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| N | `ClassName::method()` | 1–2 sentences: what this method does, when it's called, what state it reads/writes | 1 sentence: what your replacement can do | ⭐⭐⭐ | safe |

**Fun angle:** one concrete outrageous thing you could do (specific, not vague).
**Useful angle:** one concrete legitimate use case (specific tool or observability goal).

---

## Top 20 contenders

### 🏆 Most useful (legitimate tooling / observability)
| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | … | … | ✅/— | … |

### 🎓 Most educational (teaches JVM internals)
| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|

### 🎉 Most fun (outrageous demos)
| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|

### 🤯 Crazy bat shit (you probably shouldn't but…)
| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
```

## What makes a method interesting to list

Only list slots where patching would *change observable behaviour*.  Skip:
- Pure destructor slots (unless they're the only slots)
- Slots that just delegate to a superclass with no override (same address as parent slot)
- `is_VM_thread()`, `is_Java_thread()` identity predicates on non-relevant classes

Mark slots used by existing agents with `← already used by <agent>`.
For `(pure virtual)` slots: note which concrete subclass provides the implementation.

## Agents already in this repo

| Agent | What it patches |
|---|---|
| `gc-toggle` | `G1CollectedHeap::collect`, `do_full_collection`, `VM_G1CollectForAllocation::doit`, `VM_G1CollectFull::doit` |
| `thread-hider` | `JavaThread::is_hidden_from_external_view()` slot 10 |
| `thread-namer` | `JavaThread::name()` slot 22 |
| `tty-hijack` | `defaultStream::write()` slot 1 |
| `safepoint-logger` | `VMThread::evaluate_operation()` (inline trampoline, not vtable) |
| `clock-skew` | `os::javaTimeMillis/Nanos` (inline trampoline, not vtable) |
| `jit-suppressor` | `Method::set_not_compilable()` (direct call, not vtable) |

## Quality bar

- **Depth**: each method entry must explain the JVM lifecycle context, not just say "this method does X". A reader who doesn't know HotSpot internals should learn something.
- **Specificity**: fun/useful angles must name the concrete behaviour — "intercept every heap dump and insert a fake object" not "you could change the output".
- **Verified**: for the top 5 entries you implement, include the actual output from `make test` as a code block.
- Usefulness: ⭐ = curiosity, ⭐⭐⭐ = useful for tooling, ⭐⭐⭐⭐⭐ = JVM-wide impact.
- Risk: `crash` = SIGSEGV/state corruption; `medium` = hangs/OOM/silent data loss; `safe` = logging/observability only.
- Total length: aim for 800–1400 lines (depth over brevity here).

## Commit when done

```sh
git add POSSIBILITIES.md
# also add any new agent directories you created
git add -A
git commit -m "docs: add POSSIBILITIES.md — deep vtable reference with ratings, explanations, and 5 working demos"
git push
```
