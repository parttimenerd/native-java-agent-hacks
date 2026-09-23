# hotpatch framework refactor — design spec

Date: 2026-09-16  
Status: approved

---

## Goals

1. **Ergonomic API** — writing a new agent should feel obvious. One object, no casts, no boilerplate.
2. **Safe-mode slot detection** — never patch a slot without runtime symbol verification. Hardcoded slot numbers are hints only.
3. **Multi-platform** — aarch64 macOS (current), x86_64 Linux, aarch64 Linux.
4. **Structured tests** — C++ unit tests + Python integration tests; regressions caught before they reach CI.
5. **All ~26 existing agents refactored** to use the new API.

JDK scope: **JDK 25** (SapMachine 25 as verified baseline).

---

## What the ideal agent looks like

This is the north-star. Everything in the design is in service of making this work:

```cpp
// system-gc-guard.cpp — AFTER refactor (~45 lines total including replacement logic)

#include "hotpatch/hotpatch.h"
// slot definitions are now inline; no extra include needed
#include <jvmti.h>
#include <jni.h>
#include <atomic>

using execute_fn_t = void (*)(void*, int, void*);

static hp::AgentContext          g_ctx;
static std::atomic<uint64_t>    g_blocked{0};

static void replacement(void* /*self*/, int source, void* /*thread*/) {
    g_blocked.fetch_add(1, std::memory_order_relaxed);
    fprintf(stderr, "[system-gc-guard] blocked GC.run source=%d\n", source);
}

static jlong JNICALL n_blocked(JNIEnv*, jclass) {
    return (jlong)g_blocked.load(std::memory_order_relaxed);
}
static const JNINativeMethod kNatives[] = {
    { (char*)"blockedRequests", (char*)"()J", (void*)n_blocked },
};

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    return g_ctx.init(vm, options, "system-gc-guard")
        .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE, replacement)
        .natives("LDemo;", kNatives)
        .commit();
}
```

Compare to the current ~115-line version. The replacement function and natives table are agent logic — they stay. Everything else is gone.

For agents that need to call the original:

```cpp
static execute_fn_t g_orig = nullptr;

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    return g_ctx.init(vm, options, "attach-audit")
        .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE,    replacement_gc_run,    &g_orig_gc_run)
        .patch<execute_fn_t>(hp::slots::HEAPDUMP_DCMD_EXECUTE,     replacement_gc_heap_dump, &g_orig_gc_heap_dump)
        // ... more patches
        .natives("LDemo;", kNatives)
        .commit();
}
```

`patch(slot, replacement, &out_orig)` is the overload that also stores the typed original.

---

## `hp::AgentContext` — full API

### Global declaration + fluent init

```cpp
static hp::AgentContext g_ctx;   // file scope — survives past Agent_OnLoad for VMDeath

// In Agent_OnLoad:
return g_ctx.init(vm, options, "agent-name")
    .patch<Fn>(slot, replacement)            // patch, discard original
    .patch<Fn>(slot, replacement, &out_orig) // patch, store typed original
    .natives("LSig;", methods, count)        // queue native registration
    .on_death([] { /* extra cleanup */ })    // optional extra VMDeath work
    .commit();                               // install events; returns JNI_OK or JNI_ERR
```

`commit()` returns `jint` directly so it can be the return value of `Agent_OnLoad`.

### Fluent builder — each method returns `*this`

```cpp
AgentContext& init(JavaVM* vm, const char* options, const char* name);
template<typename Fn>
AgentContext& patch(const VtableSlot& slot, Fn replacement, Fn* out_orig = nullptr);
AgentContext& natives(const char* class_sig, const JNINativeMethod* methods, int count);
AgentContext& on_death(std::function<void()> fn);
jint          commit();   // terminal — installs JVMTI events
bool          ok() const; // false if any step failed
```

If any step fails, `ok()` goes false and all subsequent calls are no-ops. `commit()` returns `JNI_ERR` if `!ok()`. This means the error-handling branch is always just `return g_ctx.init(...).patch(...).commit();` — if anything failed, `commit()` surfaces it.

### Coupling mechanism (VMDeath → g_ctx)

The JVMTI VMDeath callback is a static function defined inside `AgentContext`'s implementation. It calls `g_ctx.revert_all()` and the registered `on_death` callbacks. `g_ctx` being a file-scope static is the coupling — the callback reaches it by name. This is the same pattern agents already use for their own globals. It is documented explicitly so there is no mystery.

Agents that need a custom VMDeath log line use `on_death`:

```cpp
.on_death([&] {
    HP_INFO("system-gc-guard: %llu GC requests refused", g_blocked.load());
})
```

### ClassPrepare — lazy, no ordering requirement

The `natives()` call queues a `{sig, methods, count}` registration request. The ClassPrepare callback checks the queue on every class load and calls `RegisterNatives` when a signature matches. Because the queue is checked lazily on every event, there is no ordering requirement between `natives()` and `commit()`. Agents cannot accidentally miss registration by calling `natives` "too late".

Multiple `natives()` calls are allowed (one per Java class).

### Patch failure semantics

`patch()` internally calls `VtablePatch::apply(slot, replacement)`, which calls `find_vtable_slot()`. If that returns -1 (symbol not found, scan failed), `apply` returns false, `ok()` goes false, and the entire chain short-circuits to `JNI_ERR` at `commit()`. All previously applied patches are reverted on `commit()` failure — the JVM starts clean.

---

## Safe mode — always-runtime slot detection

### The invariant

**`vtable[slot] == expected_method_addr` must hold before any patch is applied.** The hardcoded `expected_slot` in a `VtableSlot` descriptor is a performance hint, not a trusted value.

### `find_vtable_slot` — unchanged behavior, clarified contract

1. Look up `method_sym` in the shared library → `method_addr`. If not found: return -1, refuse to patch.
2. Check `vtable[expected_slot] == method_addr`. If yes: fast path, return `expected_slot`.
3. If no: scan slots 0..`max_scan` for `method_addr`. If found at slot N: log `HP_INFO` auto-recovery warning, return N.
4. If not found after scan: return -1, refuse to patch.

The framework **never** patches using the hardcoded slot number without step 2 or 3 confirming the method address. Slot numbers in the slot definitions are approximate hints for the fast path; the symbol scan is the source of truth.

### Raw-slot overload removal

`VtablePatch::apply(lib, vtable_sym, slot_number, replacement)` — the overload that trusts a bare integer — is **removed** from the public header. It is the only code path that can patch without verification.

Replacement: callers that need it for tests use `#define HP_ALLOW_RAW_SLOT` before including the header. This gate is documented and intentionally inconvenient.

`InstanceVtablePatch` raw-slot methods are **not** affected — they patch a heap-allocated copy of the vtable, never the shared read-only vtable, so a wrong slot number damages only the copy and cannot corrupt other instances.

### Startup audit (verbose mode)

After `commit()` succeeds, when `g_log_level >= 2`, the context logs the actual slot index used for every patch:

```
[hotpatch] system-gc-guard: SYSTEMGC_DCMD_EXECUTE confirmed slot 2 (expected 2)
[hotpatch] system-gc-guard: all 1 patches verified
```

If auto-recovery fired:

```
[hotpatch] system-gc-guard: SYSTEMGC_DCMD_EXECUTE moved slot 2→5 in this JVM build — auto-recovered
```

The audit runs after `commit()`, not in `init()`, because the slot list is only known after all `patch()` calls.

---

## Platform portability

### `find_symbol` — Mach-O and ELF

`find_symbol` is the foundation of everything. It currently uses Mach-O APIs (`_dyld_image_count`, `LC_SYMTAB`, `nlist_64`). These do not exist on Linux. Linux needs an ELF path.

```cpp
// hotpatch.h — dual implementation
#ifdef __APPLE__
  // current: _dyld_image_count / LC_SYMTAB / nlist_64
#else
  // new: dl_iterate_phdr + read ELF symbol table from /proc/self/maps or
  //      from the PT_DYNAMIC segment (DT_SYMTAB / DT_STRTAB / DT_HASH or DT_GNU_HASH)
#endif
```

The ELF path walks `dl_iterate_phdr` callbacks to find the image containing `lib_substr`, then reads `DT_SYMTAB`/`DT_STRTAB`/`DT_GNU_HASH` from the loaded segments to locate the symbol without file I/O. This is the only substantial new code for Linux.

### Page protection

| Platform | Mechanism | Details |
|----------|-----------|---------|
| aarch64 macOS | `vm_protect(RW)` | PPL blocks `mprotect`; `vm_protect` works on `__DATA_CONST` |
| x86_64 Linux | `mprotect(RW)` | `.data.rel.ro` is the equivalent of `__DATA_CONST` |
| aarch64 Linux | `mprotect(RW)` | Same as x86_64 Linux |

`make_writable` / `make_text_writable` / `restore_protection` gain `#ifdef __APPLE__` / `#else` paths. The `pthread_jit_write_protect_np` call is already guarded by `#ifdef __APPLE__`.

### InlinePatch trampoline

| Platform | Trampoline | Size |
|----------|-----------|------|
| aarch64 macOS + Linux | `LDR x9, #8; BR x9; <u64 addr>` | 16 bytes |
| x86_64 Linux | `movabs rax, <u64 addr>; jmp rax` | 12 bytes |

`InlinePatch` gains an `#ifdef __x86_64__` path for the encoding and bounce stub size.

### Build system

`common.mk` gains platform detection:

```makefile
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)

ifeq ($(UNAME_S),Darwin)
    LIB_EXT          = dylib
    LIB_FLAGS        = -dynamiclib -undefined dynamic_lookup
    PLATFORM_CFLAGS  =
else
    LIB_EXT          = so
    LIB_FLAGS        = -shared -fPIC
    PLATFORM_CFLAGS  = -fPIC
endif
```

All agent Makefiles change `libfoo.dylib` → `libfoo.$(LIB_EXT)`. The agent test runner already discovers the library by path; it gains the same `LIB_EXT` logic.

---

## Test framework

### C++ unit tests (`hotpatch/hotpatch_test.cpp`)

Restructure the existing ad-hoc file into named test cases with a result summary. Each test is a `bool test_NAME()` function; a top-level runner iterates them.

**Test cases:**

| Test | What it covers |
|------|---------------|
| `find_symbol_libjvm` | `find_symbol("libjvm", ...)` finds a known symbol |
| `instance_patch_single_slot` | `InstanceVtablePatch` patches one slot, reverts cleanly |
| `instance_patch_multi_slot` | `InstanceVtablePatch` patches multiple slots |
| `find_vtable_slot_correct` | fast path: expected_slot matches |
| `find_vtable_slot_wrong_expected` | pass wrong expected_slot, verify auto-recovery to correct slot |
| `find_vtable_slot_bad_symbol` | pass nonexistent method_sym, verify returns -1 |
| `vtablepatch_apply_revert` | `VtablePatch::apply(VtableSlot, ...)` patches and reverts |
| `all_vtable_slots` | `find_vtable_slot` for all 20 slots in `ALL_SLOTS[]` — all confirm or auto-recover, none return -1 |

`AgentContext` tests **cannot** run in the C++ binary because `AgentContext::init` requires a live `JavaVM*`. Those tests live in Python.

Output format:
```
[PASS] find_symbol_libjvm
[PASS] instance_patch_single_slot
...
[FAIL] find_vtable_slot_bad_symbol  ← should return -1, got 5
Results: 7 passed, 1 failed
```

Exit code 0 on all pass, 1 on any failure.

### Python integration tests (`tests/test_hotpatch.py`)

New file alongside `tests/test_agents.py`:

| Test | What it covers |
|------|---------------|
| `test_agent_context_single_patch` | `system-gc-guard` (refactored): patches, blocks a GC, reverts on exit |
| `test_agent_context_multi_patch` | `attach-audit` (refactored): all 8 patches apply and revert |
| `test_agent_context_natives` | any agent with `register_natives`: natives bridge works correctly |
| `test_safe_mode_slot_audit` | run with `verbose` option, verify slot audit lines in output |

### Regression tests

All existing `tests/test_agents.py` tests run unmodified after the refactor. Any that fail indicate a regression in agent logic (not just boilerplate).

---

## Agent refactoring scope

**26 agents** under `experiments/` that use the boilerplate patterns. Two have unusual lifetime (`gc-phase-tracer` uses `InstanceVtablePatch`, `structured-jvm-log-bridge` uses `InlinePatch`) — these are refactored to use `AgentContext` for JVMTI setup but keep their own patch objects.

Each agent change:
1. `static jvmtiEnv* g_jvmti` → `static hp::AgentContext g_ctx`
2. `static hp::VtablePatch g_patch; static Fn g_orig` → just `static Fn g_orig` (stored from `.patch()` return)
3. `Agent_OnLoad` boilerplate → fluent chain
4. `on_class_prepare` / `on_vm_death` static functions → deleted (handled by context)
5. Optional `on_death` lambda for agents that log on exit

Agents that forward to the original keep their `static Fn g_orig` at file scope (set via `patch(..., &g_orig)` overload).

---

## What does NOT change

- `hp::VtablePatch`, `hp::InstanceVtablePatch`, `hp::InlinePatch` — available for agents with non-standard lifetime, but the raw-slot `VtablePatch::apply` overload is removed.
- the inline slot definitions — all 20 descriptors unchanged.
- Agent replacement functions and business logic — untouched.
- `hotpatch_test.cpp` Makefile target — rebuilt, not renamed.

---

## File changes summary

| File | Change |
|------|--------|
| `hotpatch/hotpatch.h` | Add `AgentContext` fluent builder (~150 lines); platform `#ifdef` for `find_symbol` (ELF path), `make_writable`, `InlinePatch` trampoline; remove raw-slot `VtablePatch::apply` |
| `hotpatch/hotpatch_test.cpp` | Rewrite as named test cases with runner; ~8 test functions |
| `tests/test_hotpatch.py` | New: 4 Python integration tests for `AgentContext` |
| `common.mk` | `LIB_EXT`, `LIB_FLAGS`, `PLATFORM_CFLAGS` from `UNAME_S`/`UNAME_M` |
| `experiments/*/Makefile` | `libfoo.dylib` → `libfoo.$(LIB_EXT)` |
| `experiments/*/` | 26 agents refactored; 2 partial (keep own patch object) |

---

## Success criteria

- All 26 `make test` targets pass after refactoring (aarch64 macOS).
- `make -C hotpatch test` passes (C++ binary exits 0, all 8 test cases pass).
- `tests/test_hotpatch.py` 4 new integration tests pass.
- `attach-audit` reduces from ~230 lines to ~100 lines (boilerplate gone, logic preserved).
- `system-gc-guard` reduces from ~115 lines to ~50 lines.
- **Safe mode**: passing a `VtableSlot` with wrong `expected_slot` auto-recovers to the correct slot. Passing a nonexistent `method_sym` returns `JNI_ERR` without patching anything.
- `hotpatch.h` compiles on x86_64 Linux and aarch64 Linux (verified in CI or manually).
- `common.mk` produces `.so` on Linux, `.dylib` on macOS.
