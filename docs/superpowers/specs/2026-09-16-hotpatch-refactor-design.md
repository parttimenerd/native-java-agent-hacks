# hotpatch framework refactor — design spec

Date: 2026-09-16
Status: approved

## Goal

Make the vtable patching framework "truly easy and robust" by:
1. Eliminating repeated boilerplate in every agent (`~35 lines → ~5 lines`).
2. Providing typed access to original function pointers (no casts at call sites).
3. Adding a structured test framework (C++ unit tests + Python integration tests).
4. Refactoring all ~30 existing agents to use the new API.
5. Supporting three platforms: **aarch64 macOS**, **x86_64 Linux**, **aarch64 Linux**.
6. JDK scope: **JDK 25** (SapMachine 25 as verified baseline).

## Platform portability

### Page protection

| Platform | Mechanism | Notes |
|----------|-----------|-------|
| aarch64 macOS | `vm_protect(RW)` on `__DATA_CONST` | PPL blocks `mprotect`; `vm_protect` works |
| x86_64 Linux | `mprotect(RW)` | Standard POSIX; `__DATA_CONST` equivalent is `.data.rel.ro` |
| aarch64 Linux | `mprotect(RW)` | Same as x86_64 Linux |

`hotpatch.h` will use `#ifdef __APPLE__` / `#else` to select between `vm_protect` and `mprotect`. The existing `make_writable` / `make_text_writable` / `restore_protection` functions gain a Linux path.

### InlinePatch trampoline

| Platform | Trampoline bytes | Notes |
|----------|-----------------|-------|
| aarch64 macOS | `LDR x9, #8; BR x9; <64-bit addr>` (16 bytes) | Current implementation |
| aarch64 Linux | Same 16-byte sequence | Same ISA |
| x86_64 Linux | `movabs rax, <64-bit addr>; jmp rax` (12 bytes) | Different encoding |

`InlinePatch` gains an `#ifdef __x86_64__` path for the x86_64 trampoline. The bounce stub size adjusts accordingly.

### `pthread_jit_write_protect_np`

This Apple Silicon-specific call guards JIT writable memory. It is wrapped in `#ifdef __APPLE__` guards already in the existing code; no change needed.

### Vtable slot numbers

Slot numbers in `slot_descriptors.h` are verified on SapMachine 25 aarch64 macOS. The `find_vtable_slot()` auto-recovery mechanism handles slot drift across builds and platforms — if the slot number differs on Linux, `find_vtable_slot()` scans and recovers automatically. No platform-specific slot tables are needed; the symbol-based auto-recovery is the portability mechanism.

### Build system

`common.mk` gains platform detection:
```makefile
UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)
ifeq ($(UNAME_S),Darwin)
    PLATFORM_CXXFLAGS = -DHAVE_VM_PROTECT
    PLATFORM_LDFLAGS  = ...
else
    PLATFORM_CXXFLAGS = -DHAVE_MPROTECT
    PLATFORM_LDFLAGS  = ...
endif
```

The shared library extension (`.dylib` / `.so`) is derived from `UNAME_S` in each agent `Makefile`.

## Core API: `hp::AgentContext`

### Lifetime

Each agent declares one global context:

```cpp
static hp::AgentContext g_ctx;

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    if (!g_ctx.init(vm, options, "agent-name")) return JNI_ERR;

    auto orig = g_ctx.add_patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE, replacement_fn);
    g_ctx.register_natives("LDemo;", kNatives, std::size(kNatives));
    g_ctx.on_death([] { /* extra cleanup */ });
    g_ctx.install_events();

    return g_ctx.ok() ? JNI_OK : JNI_ERR;
}
```

`g_ctx` is a `static` file-scope object. `init()` acquires the JVMTI env and sets the log level. `install_events()` activates ClassPrepare and VMDeath callbacks. VMDeath auto-reverts all patches and calls `on_death()` callbacks. No JVMTI or patch management leaks into agent code.

### `init(vm, options, name) → bool`

- Calls `GetEnv(JVMTI_VERSION_1_2)`; sets `ok() = false` on failure.
- Calls `hp::parse_log_level(options)`.
- Records agent name for diagnostics.

### `add_patch<Fn>(slot_desc, replacement) → Fn`

- Calls `g_patch.apply(slot_desc, (void*)replacement)`.
- If apply fails, `ok()` goes false and returns `nullptr`.
- Returns `(Fn)patch.orig_fn` — typed, no cast at call site.
- All patches are stored internally; `revert_all()` is called on VMDeath.

For agents that need global access to the original: store the return value in a file-scope variable.

```cpp
static execute_fn_t g_orig = nullptr;
// in Agent_OnLoad:
g_orig = g_ctx.add_patch<execute_fn_t>(hp::slots::HEAPDUMP_DCMD_EXECUTE, replacement_fn);
```

### `register_natives(class_sig, methods, count)`

- Queues `{class_sig, methods, count}` for native registration.
- ClassPrepare fires for every loaded class; the callback calls `GetClassSignature`,
  compares to each queued signature, and calls `RegisterNatives` on match.
- Multiple `register_natives()` calls are allowed (one per Java class).

### `on_death(fn)`

- Registers a `std::function<void()>` to call on VMDeath, after patches are reverted.

### `install_events()`

- Sets JVMTI callbacks and enables ClassPrepare + VMDeath.
- Must be called after all `add_patch` / `register_natives` / `on_death` calls.

### `ok() const → bool`

- False if init failed, any patch failed, or any event setup failed.

### Multi-patch agents

Agents like `attach-audit` that patch 8 slots each call `add_patch` 8 times:

```cpp
g_orig_heapdump    = g_ctx.add_patch<execute_fn_t>(hp::slots::HEAPDUMP_DCMD_EXECUTE, ...);
g_orig_jfr_start   = g_ctx.add_patch<execute_fn_t>(hp::slots::JFR_START_DCMD_EXECUTE, ...);
// ... 6 more
```

No separate `VtablePatch` globals, no separate cast lines.

## `TypedPatch<Fn>` (internal)

`AgentContext::add_patch` stores patches as `hp::VtablePatch` internally but exposes the typed original via the return value. No public `TypedPatch` type is needed; the pattern is:

```cpp
static Fn g_orig = g_ctx.add_patch<Fn>(slot, replacement);
```

The existing `hp::VtablePatch` and `hp::InstanceVtablePatch` are unchanged and remain available for agents with unusual lifetime requirements.

## Test framework

### C++ unit tests (`hotpatch/hotpatch_test.cpp`)

Restructure the existing 222-line ad-hoc file into named test cases with a result summary:

```
[PASS] find_symbol — libjvm found
[PASS] InstanceVtablePatch single slot
[PASS] InstanceVtablePatch multi-slot
[PASS] find_vtable_slot JAVATHREAD_NAME
[PASS] find_vtable_slot HEAPDUMP_DCMD_EXECUTE
... (all 20 slots)
[PASS] AgentContext init/add_patch/ok
Results: 25 passed, 0 failed
```

Each test is a named function returning `bool`. A top-level runner iterates them and counts results. Exit code 0 on all pass, 1 on any failure.

### Python integration tests (`tests/test_hotpatch.py`)

New file alongside existing `tests/test_agents.py`:

- `test_all_slots_verify` — runs a small agent that calls `find_vtable_slot()` for all 20 slots; checks no "ERR" lines and sees 20 "verified" lines.
- `test_agent_context_smoke` — runs one of the refactored agents (e.g., `system-gc-guard`) and checks it patches + reverts cleanly.
- `test_agent_context_multi_patch` — runs `attach-audit` (8 patches) and verifies all 8 apply/revert.

### Existing agent tests

The ~30 existing `tests/test_agents.py` tests are regression-tested after refactoring.

## Agent refactoring scope

All agents under `experiments/` that use the pattern:
- `GetEnv → SetEventCallbacks → SetEventNotificationMode×2` (JVMTI setup)
- `GetClassSignature → strcmp → Deallocate → RegisterNatives` (native registration)
- `g_patch.orig_fn` cast at point of use

Estimated ~30 agents. Each is updated to:
1. Replace file-scope `g_jvmti` + `g_patch` with `g_ctx`.
2. Replace `Agent_OnLoad` boilerplate with `g_ctx.init / add_patch / register_natives / install_events`.
3. Replace `(execute_fn_t)g_patch.orig_fn` with the return value of `add_patch`.
4. Remove now-unused `on_class_prepare` / `on_vm_death` functions (or reduce to on_death lambda).

## What does NOT change

- `hp::VtablePatch`, `hp::InstanceVtablePatch`, `hp::InlinePatch` — API unchanged.
- `hotpatch/slot_descriptors.h` — unchanged.
- Agent logic (replacement functions, counters, policy decisions) — unchanged.
- Existing `Makefile` build system — unchanged.
- `DUMPWRITER_FLUSH` slot descriptor (used by heap-dumper-sanitizer) — already correct.

## File changes summary

| File | Change |
|------|--------|
| `hotpatch/hotpatch.h` | Add `AgentContext` class (~150 lines); platform-conditional `make_writable`/`InlinePatch` |
| `hotpatch/hotpatch_test.cpp` | Restructure into named test cases (~+100 lines) |
| `tests/test_hotpatch.py` | New file, 3 integration tests |
| `common.mk` | Platform detection (`UNAME_S`/`UNAME_M`); `.dylib`/`.so` extension variable |
| `experiments/*/Makefile` | Use `$(LIB_EXT)` instead of hardcoded `.dylib` |
| `experiments/*/` | ~30 agents refactored |

## Success criteria

- All existing `make test` targets pass after refactoring (on aarch64 macOS).
- `make -C hotpatch test` passes (C++ test binary exits 0).
- New `tests/test_hotpatch.py` tests pass.
- `attach-audit` (worst-case multi-patch) reduces from ~130 lines to ~60 lines.
- `system-gc-guard` (typical single-patch) reduces from ~115 lines to ~60 lines.
- `hotpatch.h` compiles without error on x86_64 Linux and aarch64 Linux (CI or manual check).
- `common.mk` produces `.so` on Linux, `.dylib` on macOS via `$(LIB_EXT)`.
