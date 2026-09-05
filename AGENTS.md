# AGENTS.md — rules for AI agents working in this repo

This file is authoritative. Follow it exactly. If it conflicts with a general
coding guideline, this file wins.

---

## What this repo is

Low-level JVMTI agents that manipulate JVM internals on aarch64 macOS and
Linux amd64, verified on OpenJDK / SapMachine 25. Research code — not a
library, not production software.

---

## Hard rules

### 1. No Java-visible bytecode changes

`RedefineClasses` and `RetransformClasses` are banned. The bytecode stream
that the JVM loaded must never be altered. Patching C++ entry-point pointers
(`_from_interpreted_entry`, `_i2i_entry`) is fine — those are interpreter
dispatch slots, not bytecode.

### 2. No JVMTI debugger APIs in new agents

These are banned in any new or updated agent:

- `SetBreakpoint` / `ClearBreakpoint`
- `ForceEarlyReturn` (any variant)
- `SetLocalVariable` / `GetLocalVariable` on live frames
- `PopFrame`
- `NotifyFramePop`

`math-random-override` uses `ForceEarlyReturn` and is kept as a
documented comparison example showing what *not* to do; it will be rewritten
to use `Method*` surgery. `npe-stub` uses the `EXCEPTION` event (not a
debugger capability) and is a legitimate exception.

### 3. Sanctioned interception techniques

New agents must use one of:

| Technique | Use for |
|---|---|
| `hp::VtablePatch` | Patch a shared C++ vtable slot (all instances) |
| `hp::InstanceVtablePatch` | Patch one object's vtable without touching others |
| `Method*` surgery (`_from_interpreted_entry` / `_i2i_entry`) | Intercept static Java methods (no vtable) |
| JNI field read/write | Read or update Java object fields |
| Mach-O symbol scan (`hp::find_symbol`) | Locate private JVM symbols at runtime |

### 4. Vtable slots: compile-time constants + runtime auto-recovery

Vtable slot numbers live in `hotpatch/slot_descriptors.h` as
`hp::slots::*` `VtableSlot` descriptors. Each descriptor carries an
`expected_slot` integer (the verified value on SapMachine 25) and
`hp::find_vtable_slot` scans the live vtable at runtime to confirm or
auto-recover if the slot has moved. This is the only way to reference vtable
slots — no bare integer literals.

### 5. Struct offsets: runtime discovery via `gHotSpotVMStructs`

Hard-coded byte offsets into HotSpot structs are forbidden. All struct field
offsets must be read at agent load time from `gHotSpotVMStructs` (the same
introspection table used by async-profiler and `jhsdb`). Exception: the
`eetop` field on `java.lang.Thread` is accessed by name via JNI `GetFieldID`
and does not require `gHotSpotVMStructs`.

### 6. Every agent must revert all patches on VMDeath

Register a `VMDeath` JVMTI callback. Inside it, call `.revert()` on every
`VtablePatch` and `InstanceVtablePatch`, free any allocated vtable copies,
and clear every `Method*` entry-point swap. The JVM must be in an unmodified
state when `VMDeath` returns. `gc-disabler` is a documented exception (its
design is load-and-forget; see its README).

### 7. No deliberate heap corruption

Agents must not intentionally corrupt the Java heap, object headers, or
Metaspace in ways that leave the JVM unable to continue. An OOM caused by
suppressing GC is a side effect, not deliberate corruption. `npe-stub`
mode 2 is explicitly labelled a crash demo and must not be used as a model.

### 8. No re-entrant JVM calls from hot paths

Replacement functions installed in vtable slots or as `Method*` stubs run
inside JVM internals. They must not:

- Allocate Java objects via JNI (triggers GC, can deadlock)
- Call `fprintf` / `malloc` while holding a JVM lock (tty-hijack pre-allocates
  for this reason)
- Invoke any JVMTI function that requires a safepoint
- Call back into patched methods recursively

Use only async-signal-safe operations (atomic reads/writes, pre-allocated
buffers, `snprintf` into stack buffers) in hot-path replacements.

---

## Platform and version rules

- **Target JVM:** OpenJDK 25 and SapMachine 25
- **Verified platforms:** aarch64 macOS Sequoia, Linux amd64 (per-agent — see
  each agent's `Verified on:` section)
- Each agent's README must list its `Verified on:` platforms explicitly
- Slot numbers and symbol names in `slot_descriptors.h` are SapMachine 25
  values; mark clearly if they differ on other builds

---

## Build rules

- All agents use `common.mk` (`include ../common.mk`)
- C++ standard: C++17
- Compiler: Clang++ with `-O1 -Wall`
- Every agent directory must have: `all`, `test`, `check`, `clean` make targets
- `check` must print `PASS: <agent-name>` on success and exit non-zero on failure
- Root `make check` runs `check` in every agent directory

---

## Testing rules

- Every agent must have a `make test` target with at least one assertion
  (not just "does it build")
- Behavioural assertions live in `tests/test_agents.py` (pytest) and
  `tests/run_tests.sh`
- CI runs `pytest tests/test_agents.py -v` — all tests must pass
- `npe-stub` mode 2 is exempt from runtime testing (crash demo)
- `gc-disabler` smoke test is build-only in CI (requires large heap)

---

## What not to do

- Do not add agents that modify `.class` files on disk or in memory
- Do not use `Instrumentation` (the Java agent API, `java.lang.instrument`)
- Do not use `sun.misc.Unsafe` from Java code as the primary interception
  mechanism (JNI field access is fine for reading fields, not for patching
  dispatch)
- Do not write agents that only work with `-Xint` unless that limitation is
  explicitly documented and accepted
- Do not add `HOTPATCH_TEST_AGENT`-style guards without updating the
  corresponding `make test` target
