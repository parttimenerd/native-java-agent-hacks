# Agent task: generate POSSIBILITIES.md

You are working in the repo at `/Users/i560383_1/code/experiments/native-java-agent-hacks`.

## What to produce

Write `POSSIBILITIES.md` at the repo root. It must be a curated reference of
interesting C++ vtable classes in HotSpot's `libjvm.dylib` that a JVMTI agent
author could patch.  Skip pure compiler-IR noise (LIR nodes, C2 graph nodes,
register allocator internals, etc.).  Focus on classes that control observable
JVM behaviour.

For every class and method, you must **rate** hotpatch usefulness on two axes:

- **Usefulness** (1–5): how much impact patching this has on observable JVM behaviour
- **Risk** (crash / medium / safe): what happens if your replacement is buggy

Then produce:
- A full class-level summary table (all categories)
- Per-class method tables with slot, method, description, usefulness, risk
- A **Top 20** section at the end, broken into four categories

## Tool you have

```sh
LIBJVM=/Users/i560383_1/.sdkman/candidates/java/25-sapmchn/lib/server/libjvm.dylib

# Dump all slots of a class (plain name or mangled symbol)
python3 hotpatch/dump_vtable.py $LIBJVM <ClassName> [N_SLOTS]

# Search for classes by substring
python3 hotpatch/dump_vtable.py --search $LIBJVM <substring>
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
| `Jfr` | JFR recorder, sampler, thread, event throttler |

## POSSIBILITIES.md format

```markdown
# POSSIBILITIES.md — patchable HotSpot vtable classes

> Generated from SapMachine 25 aarch64.  Slot numbers are version-specific.
> Use `python3 hotpatch/dump_vtable.py $LIBJVM <ClassName>` to verify.

## How to read this file
- **Slot** — 0-based index relative to the vptr base (skip offset-to-top and RTTI header).
- **Usefulness** — 1 (minor) to 5 (JVM-wide impact).
- **Risk** — crash / safe / medium.
- Use `hp::VtablePatch` for shared vtables, `hp::InstanceVtablePatch` for per-object.

---

## Class summary table

| Class | Category | Usefulness | Notes |
|-------|----------|------------|-------|
| `VM_GC_Operation` | VM ops | ⭐⭐⭐⭐⭐ | … |
| … | … | … | … |

---

## <Category name>

### `ClassName` (`__ZTVNNClassName`)

One sentence: what this class is and why it matters.

| Slot | Method | What patching it does | Usefulness | Risk |
|------|--------|----------------------|------------|------|
| N | `Method::name()` | … | ⭐⭐⭐ | safe |

**Fun angle:** one sentence on the outrageous thing you could do.
**Useful angle:** one sentence on the legitimate use case.

---

## Top 20 contenders

### 🏆 Most useful (legitimate tooling / observability)
| Rank | Class | Method | Why |
|------|-------|--------|-----|
| 1 | … | … | … |

### 🎓 Most educational (teaches JVM internals)
| Rank | Class | Method | Why |
|------|-------|--------|-----|

### 🎉 Most fun (outrageous demos)
| Rank | Class | Method | Why |
|------|-------|--------|-----|

### 🤯 Crazy bat shit (you probably shouldn't but…)
| Rank | Class | Method | Why |
|------|-------|--------|-----|
```

## What makes a method interesting to list

Only list slots where patching would *change observable behaviour*.  Skip:
- Pure destructor slots (unless they're the only slots)
- Slots already used by an existing agent (mark those with `← already used by <agent>`)
- Slots that just delegate to a superclass with no override (same address as parent)

For `(pure virtual)` slots: note which concrete subclass provides the implementation.

## Agents already in this repo (do not re-invent)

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

- Usefulness stars: ⭐ = curiosity only, ⭐⭐⭐ = useful for tooling, ⭐⭐⭐⭐⭐ = JVM-wide observable impact
- Fun/useful angles must be concrete and specific — not "you could change behaviour".
- Risk column: `crash` if wrong implementation will SIGSEGV/corrupt state; `medium` if it may cause hangs or OOM; `safe` if it only affects logging/observability.
- Keep descriptions short — this file is a reference, not a tutorial.
- Total length: aim for 500–900 lines.

## Commit when done

```sh
git add POSSIBILITIES.md && git commit -m "docs: add POSSIBILITIES.md — curated patchable vtable reference with ratings and top 20" && git push
```
