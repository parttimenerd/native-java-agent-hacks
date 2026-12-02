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

These are banned in all agents:

- `SetBreakpoint` / `ClearBreakpoint`
- `ForceEarlyReturn` (any variant)
- `SetLocalVariable` / `GetLocalVariable` on live frames
- `PopFrame`
- `NotifyFramePop`

### 3. Sanctioned interception techniques

Agents must use one of:

| Technique | Use for |
|---|---|
| `hp::VtablePatch` | Patch a shared C++ vtable slot (all instances) |
| `hp::InstanceVtablePatch` | Patch one object's vtable without touching others |
| `Method*` surgery (`_from_interpreted_entry` / `_i2i_entry`) | Intercept any Java method (instance or static); works without a vtable |
| `hp::InlinePatch` | In-place trampoline into a non-virtual static function (no vtable, no Method*) |
| JNI field read/write | Read or update Java object fields |
| Mach-O/ELF symbol scan (`hp::find_symbol`) | Locate private JVM symbols at runtime |
| `TemplateInterpreter::_normal_table` / `_active_table` patch | Intercept every dispatch of a given bytecode in the template interpreter; generates wrapper codelets that call a C hook then jump the original handler |

Standalone C++ demos (no JVM) that explain a technique are encouraged. Place
them in the agent directory (e.g. `hello-patch/vtable_demo.cpp`) and build them
from the agent's `Makefile` as a secondary target.

### 4. Vtable slots: compile-time constants + runtime auto-recovery

Vtable slot numbers live in the slot definitions as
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

### 6. Every agent must revert all patches on VMDeath and unload/removal

Register a `VMDeath` JVMTI callback. Also register `Agent_OnUnload` and use
the same cleanup path there when an agent is removed or unloaded. Inside the
cleanup path, call `.revert()` on every `VtablePatch` and `InstanceVtablePatch`,
free any allocated vtable copies, and clear every `Method*` entry-point swap.
The JVM must be in an unmodified state when `VMDeath` returns and when the
agent is unloaded.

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

### 9. Symbol names: named constants, never raw literals

Raw mangled symbol strings (`"__ZN8Universe14_collectedHeapE"`) and raw
private library symbols (`"_tty"`) must never appear at a call site. Declare
each symbol once with `HP_MANGLE(ident, "...")` (Itanium-mangled names; the
macro static-asserts the `_Z`/`__Z` prefix) or `HP_CSYM(ident, "...")` (plain
C/JNI names), with the demangled meaning in the comment next to the
declaration, and pass the constant. Symbols used by more than one agent live
in `namespace hp::syms` in `hotpatch.h`; agent-specific ones go at file scope
of the agent's `.cpp`. Never "normalize" an existing working literal when
naming it — `find_symbol` strips exactly one leading underscore from the
query, so `"__Z…"` and `"_Z…"` are different probes on some platforms.
A pytest gate (`tests/agents/test_meta.py`) scans for raw symbol
literals outside `HP_MANGLE`/`HP_CSYM` declarations.

### 10. Checked JVMTI lifecycle glue

Agents must not call `SetEventCallbacks`, `SetEventNotificationMode`, or
`AddCapabilities` directly and drop the return value — a silently denied
capability or event turns the agent into a silent no-op. Route them through
the checked wrappers in `hotpatch/hotpatch_jni.h`:
`hp::add_capabilities()`, `hp::set_event_callbacks()`, `hp::enable_events()`,
`hp::setup_events()` (callbacks + events in one call). Each logs
`<agent>: <what> failed: JVMTI_ERROR_<name>` and returns `false` so
`Agent_OnLoad` can bail with `JNI_ERR`. A pytest gate
(`test_event_glue_goes_through_checked_helpers` in
`tests/agents/test_hygiene_gates.py`) scans for raw calls outside the wrappers
(only documented special cases are exempted, e.g. `npe_hijack` mode 1, which
logs the raw error codes deliberately).

---

## Platform and version rules

- **Target JVM:** OpenJDK 25 and SapMachine 25
- **Verified platforms:** aarch64 macOS Sequoia, Linux amd64 (per-agent — see
  each agent's `Verified on:` section)
- Each agent's README must list its `Verified on:` platforms explicitly
- Slot numbers and symbol names in the slot definitions are discovered
  dynamically at load time

---

## Build rules

- All agents use `common.mk` (`include ../common.mk`)
- C++ standard: C++17
- Compiler: Clang++ with `-O1 -Wall`
- Every agent directory must have: `all`, `test`, `check`, `clean` make targets
- `check` must print `PASS: <agent-name>` on success and exit non-zero on failure
- Root `make check` runs `check` in every agent directory

## Lint and formatting

- C++ style is enforced by clang-format (`.clang-format`) and clang-tidy
  (`.clang-tidy`), pinned to LLVM 20. CI runs `make format-check` and
  `make tidy` on every push.
- Run `make format` at the repo root before committing. Homebrew LLVM works
  locally: `make tidy CLANG_TIDY=/opt/homebrew/opt/llvm/bin/clang-tidy`.
- `make tidy` needs a hotpatch build first (`make -C hotpatch all`) because
  the hotpatch test TUs include doctest headers.
- Suppress false positives with a short, single-line `// NOLINTNEXTLINE(check)`
  comment plus the reason. clang-format reflows long comments, and a wrapped
  `NOLINTNEXTLINE` silently stops suppressing.

---

## Testing rules

- Every agent must have a `make test` target with at least one assertion
  (not just "does it build")
- Behavioural assertions live in `tests/agents/test_<agent_name>.py` (pytest)
- CI runs `pytest tests/ -v` — all tests must pass
- `npe-stub` mode 2 is exempt from runtime testing (crash demo)
- `Method*` surgery demos that require `-Xint` must document this in their
  README and in the `make check` target comment

---

## What not to do

- Do not add agents that modify `.class` files on disk or in memory
- Do not use `Instrumentation` (the Java agent API, `java.lang.instrument`)
- Do not use `sun.misc.Unsafe` from Java code as the primary interception
  mechanism (JNI field access is fine for reading fields, not for patching
  dispatch)
- Do not write agents that only work with `-Xint` unless that limitation is
  explicitly documented and accepted. `Method*` surgery demos that suppress
  or redirect Java methods often require `-Xint` to prevent JIT-compiled
  callers from bypassing the patched interpreter entry — this is acceptable
  when stated in the README and enforced by the `make check` target.
- Do not add `HOTPATCH_TEST_AGENT`-style guards without updating the
  corresponding `make test` target
