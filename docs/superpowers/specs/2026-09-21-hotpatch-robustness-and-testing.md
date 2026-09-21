# hotpatch.h — Robustness, Testing, Cross-Platform & Logging Design

## Goal

Make `hotpatch.h` robust, well-tested, and seamlessly portable across macOS/aarch64, Linux/x86_64, and Linux/aarch64 — with the same source code, a CI matrix that exercises all three targets, and structured verbose logging via spdlog that gives full observability into every patch applied and every vtable slot resolved.

## Constraints

- `hotpatch.h` stays a **single header file** — no split into sub-headers. Simplicity of use is paramount.
- No Windows support.
- Target architectures: aarch64 (macOS + Linux) and x86_64 (Linux).
- C++17.
- doctest is the test framework (pulled via CMake `FetchContent`).
- spdlog is the logging backend (pulled via CMake `FetchContent`). Agents that are built with plain `make`/`common.mk` continue to work with the existing `HP_ERR`/`HP_INFO`/`HP_DBG` fprintf-based macros — spdlog is opt-in via `#define HP_USE_SPDLOG` before including the header.
- `hotpatch/` gets a `CMakeLists.txt`; experiments keep `common.mk` and can optionally add their own `CMakeLists.txt` later.

---

## 1. Header organisation (internal)

`hotpatch.h` stays one file but its internal structure is tightened:

- Each logical section is clearly delimited with a comment banner and a section number.
- All platform branches (`#ifdef __APPLE__` / `#ifdef __aarch64__` / etc.) are confined to named `inline` helpers, never scattered inside higher-level logic. E.g. `detail::platform_make_writable()`, `detail::platform_icache_flush()`, `detail::platform_alloc_exec_page()`, `detail::platform_free_exec_page()`.
- `find_symbol` macOS and ELF branches remain in the same file but are cleanly separated by a single `#ifdef __APPLE__` block with no nested platform ifdefs inside each branch.
- The public API is redesigned for simplicity (see §3): `find_symbol`, `make_writable`, `VtableSlot`, `scan_vtable_base`, `patch_vtable`, `patch_inline`, `patch_instance_vtable`, `VtablePatch`, `InlinePatch`, `InstanceVtablePatch`, `AgentContext`, `clear_symbol_cache`.

---

## 2. Logging

### 2a. Two-backend design

`hotpatch.h` supports two logging backends selected at compile time:

**Backend 1 (default): fprintf to stderr**
Used when `HP_USE_SPDLOG` is not defined. Same `HP_ERR`/`HP_INFO`/`HP_DBG` macros as today. Zero dependencies, works in any build. Log level controlled by `hp::g_log_level` (0=errors, 1=info, 2=debug).

**Backend 2: spdlog**
Activated by `#define HP_USE_SPDLOG` before including `hotpatch.h`. Requires spdlog headers to be on the include path (provided by the CMake build). Uses a dedicated `"hotpatch"` logger. `HP_ERR`/`HP_INFO`/`HP_DBG` macros are redefined to call `spdlog::get("hotpatch")->error/info/debug(...)` — so all call sites in `hotpatch.h` are unchanged; only the macro definitions differ.

The logger is initialised once in `hp::init_logging()`, called automatically by `AgentContext` construction and also available for standalone use. It must not be initialised more than once (guarded by `std::once_flag`).

### 2b. Log level control

Level is resolved in this priority order (highest wins):

1. **Agent options string** — `quiet` → error, `verbose` → debug, `trace` → trace. Passed to `hp::parse_log_level(options)` in `Agent_OnLoad`. Takes highest priority because it is the most specific signal.
2. **`HOTPATCH_LOG` environment variable** — values: `error`, `warn`, `info`, `debug`, `trace`. Read once at first `hp::init_logging()` call.
3. **Default** — `info`.

`parse_log_level` is updated to respect `HOTPATCH_LOG` env var and support the new `trace` level (maps to spdlog `trace`, or level 3 in the fprintf backend).

### 2c. What gets logged at each level

**error (always on)**
- Symbol not found
- `make_writable` / `vm_protect` / `mprotect` failure with errno/kern_return
- `InlinePatch` / `VtablePatch` apply failure with reason
- Slot not found after full scan

**info (default)**
- Every `VtablePatch` applied: slot index, vtable symbol, replacement address, original address
- Every `VtablePatch` reverted: slot index, vtable symbol, original address restored
- Every `InlinePatch` applied: symbol name, address, replacement address
- Every `InlinePatch` reverted: symbol name, original bytes restored
- Every `InstanceVtablePatch` applied: object address, slot, replacement
- `AgentContext` init summary: agent name, JVM version string, number of patches
- `AgentContext` VMDeath: patches reverted

**debug**
- `find_symbol` cache hit: symbol name, address, lookup time in ns
- `find_symbol` cache miss: symbol name, library scanned, scan time in µs
- `patch_vtable` slot found: slot index, address
- `make_writable` page range, protection flags before/after
- Bounce stub allocated at address

**trace (new level)**
- Every vtable entry examined during `scan_vtable_base`: slot index, address
- Every Mach-O image / ELF phdr visited during `find_symbol`: image name
- Every `nlist_64` / ELF symbol table entry examined: symbol name (expensive — trace only)
- Trampoline bytes written to `InlinePatch` target: hex dump of 16 bytes before/after

### 2d. Structured log fields (spdlog backend only)

When `HP_USE_SPDLOG` is defined, patch events are logged as structured fields using spdlog's fmt-based formatting, making them grep/jq-friendly in CI output:

```
[hotpatch] [info] VtablePatch applied  vtable=__ZTV... slot=0 orig=0x... repl=0x... desc="VM_G1CollectForAllocation::doit()"
[hotpatch] [info] InlinePatch applied  sym=_ZN2os14javaTimeMillisEv addr=0x... repl=0x...
[hotpatch] [info] VtablePatch reverted vtable=__ZTV... slot=0 orig=0x... restored
```

### 2e. Patch inventory on demand

`hp::log_patch_inventory()` — a new free function that dumps a summary of all currently active patches to the log at `info` level:

```
[hotpatch] [info] === patch inventory ===
[hotpatch] [info]   [0] VtablePatch   __ZTV25VM_G1CollectForAllocation slot=0  orig=0x... repl=0x...
[hotpatch] [info]   [1] InlinePatch   _ZN2os14javaTimeMillisEv         addr=0x... repl=0x...
[hotpatch] [info] === 2 active patches ===
```

`AgentContext` does not call `log_patch_inventory()` automatically — call it manually after `ok()` to get a snapshot of what was applied. Also callable from signal handlers or debug tools.

To support this, `hotpatch.h` maintains a process-global patch registry (`detail::g_patch_registry`) — a fixed-size array of `PatchRecord` structs (max 64 entries) recording type, addresses, description, and active state. `VtablePatch::apply` and `InlinePatch::apply` register on apply; `revert()` marks the entry inactive. Thread-safe via a `pthread_spinlock_t`.

---

## 3. API redesign + robustness improvements

### 3a. Simplified patch API

Two forms exist: **free functions** for standalone/transient patches (agent manages lifetime), and **`AgentContext` members** for tracked patches (context owns and reverts on destruction).

**Free functions** — return patch by value, agent stores and manages it:

```cpp
using DitFn = void(*)(void*);

// Transient vtable patch — apply/revert manually, agent owns the object
hp::VtablePatch<DitFn> p = hp::patch_vtable<DitFn>(
    "libjvm", "__ZTV25VM_G1CollectForAllocation",
    "_ZN25VM_G1CollectForAllocation4doitEv", my_hook);
p.orig(self);        // call original — no cast
p.revert();          // restore
p.apply();           // re-apply (transient patch pattern)

// Transient inline patch
hp::InlinePatch<MillisFn> p2 = hp::patch_inline<MillisFn>(
    "libjvm", "_ZN2os14javaTimeMillisEv", my_hook2);
p2.orig();           // bounce stub — calls original

// Per-instance patch — no Fn template, orig is void* (caller casts)
hp::InstanceVtablePatch p3 = hp::patch_instance_vtable(obj, slot, (void*)hook, n);
```

**`AgentContext` members** — context owns patches, reverts all on destruction:

```cpp
hp::AgentContext ctx("my-agent", jvm);
auto& p1 = ctx.patch_vtable<DitFn>("libjvm", "__ZTV...", "_ZN...", my_hook);
auto& p2 = ctx.patch_inline<MillisFn>("libjvm", "_ZN2os...", my_hook2);
// p1.orig / p2.orig typed, callable directly — no cast
```

`patch_vtable<Fn>` / `patch_inline<Fn>` `static_assert` that `Fn` is a function pointer type. The patch object has:
- `orig` — typed `Fn` pointer to the original (vtable) or bounce stub (inline). Null if patch failed.
- `is_active()` — true if currently applied.
- `revert()` — idempotent, safe to call multiple times.
- `apply()` — re-apply after revert; supports transient apply/revert cycles.

`VtableSlot` becomes `{ lib, vtable_sym, method_sym, description }` — no `expected_slot`, always scans. `slot_descriptors.h` and `hotpatch/slots/` are deleted; each agent defines its slots inline. All existing experiments are updated.

Failure is logged via `HP_ERR` at the point it occurs. `orig` is null on failure; `is_active()` is false.

### 3b. `AgentContext` — apply-all, collect-all-errors, RAII revert

```cpp
hp::AgentContext ctx("my-agent", jvm);

// patch_vtable<Fn> types orig, static_asserts Fn is a function pointer
auto& p1 = ctx.patch_vtable<DitFn>("libjvm", "__ZTV...", "_ZN...doit...", my_hook);
auto& p2 = ctx.patch_inline<MillisFn>("libjvm", "_ZN2os...", my_hook2);

// p1.orig / p2.orig are typed and callable directly from hooks — no cast needed

// Register JNI native methods (optional)
ctx.natives("Lcom/example/Agent;", kNativeMethods, kNativeCount);

if (!ctx.ok()) {
    // ctx.error_message() → first failure reason as std::string_view
    return JNI_ERR;  // ~AgentContext reverts all successfully-applied patches
}
// VMDeath: call ctx.revert_all() from your JVMTI VMDeath callback
```

`AgentContext` is safe to call `patch_vtable` / `patch_inline` / `patch_instance_vtable` from any thread or JVMTI callback (e.g. VMInit) after construction — not only from `Agent_OnLoad`. References returned by `ctx.patch_vtable<Fn>` are valid only for the lifetime of `ctx` — do not store them beyond `ctx`'s scope.

Rules:
- **All patches are always attempted** — no short-circuit on failure. Each failure logs independently.
- **`ok()` returns false if any patch failed.**
- **`error_message()` returns the first failure reason** as `std::string_view` (empty if `ok()`).
- **`~AgentContext` reverts all active patches** unconditionally.
- No `on_death` callback — agents use JVMTI `VMDeath` directly for cleanup, which is the right place.

`commit()` is removed — patches apply immediately when registered.

### 3c. Other robustness hardening

- **`find_symbol` null guard**: if `lib_substr` or `sym_name` is null, return nullptr immediately with an error log (currently UB).
- **`scan_vtable_base` readable-page guard**: before scanning, verify `base` points to readable memory using `mincore` (Linux) or `vm_region` (macOS). If not readable, return -1 with error. This prevents SIGSEGV on a corrupt vtable pointer.
- **`InlinePatch` minimum-size guard**: before overwriting, verify the target function is at least 16 bytes by checking there is no `RET`/`BLR`/`BR` instruction in the first 16 bytes on aarch64, or `RET`/`JMP` in the first 12 bytes on x86_64. If the function is too short, `patch_inline` returns an inactive patch with a clear error.
- **`VtablePatch` double-apply guard**: calling `apply()` on a `VtablePatch` object that is already active logs an error and returns false without overwriting `orig`. The factory `patch_vtable` always constructs a new inactive patch first, so this guard only triggers on explicit `apply()` calls after a previous `apply()`.
- **`make_writable` alignment**: add explicit page-alignment rounding internally so callers don't need to know the page size.
- **`InlinePatch` icache coherency**: after revert, flush the icache for the restored bytes (currently only flushed on apply).

---

## 4. Test structure

```
hotpatch/
  hotpatch.h               ← single header, redesigned API + robustness hardening
  CMakeLists.txt           ← NEW: builds tests + bench, FetchContent for spdlog + doctest
  hotpatch_bench.cpp       ← updated: local slot array, no slot_descriptors.h
  hotpatch_test.cpp        ← retired; deleted in same PR as new suite going green

  tests/
    doctest.h              ← vendored fallback (used when building without CMake)
    test_platform.cpp      ← make_writable, restore_protection, write_ptr_atomic
    test_symbol.cpp        ← find_symbol, cache, null guards
    test_vtable.cpp        ← scan_vtable_base, patch_vtable, InstanceVtablePatch
    test_inline.cpp        ← patch_inline, bounce stub, size guard
    test_agent_context.cpp ← NEW: AgentContext API — ok(), error_message(), RAII revert
    test_robustness.cpp    ← null/invalid inputs, stress, concurrent
    test_logging.cpp       ← NEW: log level resolution, env var, structured output, inventory
    test_agent.cpp         ← JVM-mode only: full agent lifecycle
    Makefile               ← fallback for non-CMake builds (uses vendored doctest.h)
```

`hotpatch/CMakeLists.txt` uses `FetchContent` to pull:
- `spdlog` (pinned tag `v1.14.1`)
- `doctest` (pinned tag `v2.4.11`)

Defines targets:
- `hotpatch_standalone_tests` — all `test_*.cpp` compiled as one binary, `HP_USE_SPDLOG` on, no JVM
- `hotpatch_standalone_tests_asan` — same with `-fsanitize=address,undefined` (Linux) or `-fsanitize=undefined` (macOS)
- `hotpatch_agent_tests` — agent `.dylib`/`.so` for JVM-mode tests, `HP_USE_SPDLOG` on
- `hotpatch_bench` — benchmark agent

Each `test_*.cpp` (except `test_agent.cpp`) compiles to both standalone and agent modes via `#ifdef HOTPATCH_TEST_AGENT`.

---

## 5. Test coverage

### 5a. Unit tests (no JVM, standalone)

**test_platform.cpp**
- `make_writable` on a stack-allocated page: write succeeds, value readable after write.
- `make_writable` on a `mmap(PROT_READ)`-only page: write succeeds after call.
- `restore_protection` correctness: after restoring to read-only, verify via `/proc/self/maps` (Linux) or `vm_region` (macOS). Signal-based fault tests are avoided (break under ASan).
- `write_ptr_atomic` writes a pointer-sized value atomically; value is readable immediately after.
- `make_writable` with an unaligned address: internally rounds to page boundary, succeeds.
- Fault injection: `make_writable(nullptr, 64)` returns false, no crash.
- Fault injection: `make_writable` on an unmapped address returns false, no crash.
- `make_writable` + `restore_protection` round-trip: protection flags correct after restore.

**test_symbol.cpp**
- `find_symbol` finds `printf` in `libSystem`/`libc` using well-known path substring.
- Wrong lib substring returns nullptr.
- Correct lib substring, nonexistent symbol name returns nullptr.
- Cache hit: second call < 100 ns (timed with `clock_gettime`).
- `clear_symbol_cache` causes re-scan (verified by timing: next call takes > 1 µs).
- Fault injection: `find_symbol(nullptr, "printf")` returns nullptr, no crash.
- Fault injection: `find_symbol("libc", nullptr)` returns nullptr, no crash.
- Repeated `find_symbol` with same args: always returns same non-null address.
- `find_symbol` with lib substring matching multiple libraries: returns first match, no crash.

**test_vtable.cpp**
- All 13 existing `scan_vtable_base` tests migrated verbatim (no fast-path tests — always scans).
- `scan_vtable_base` with `base` pointing to an unreadable page: returns -1, no crash (readable-page guard).
- `scan_vtable_base` with all-zeros page: returns -1, no crash.
- `scan_vtable_base` with all-ones page: returns -1, no crash.
- `patch_vtable` on a synthetic C++ object: virtual call redirects to replacement, `is_active()` true.
- `patch_vtable` revert: virtual call returns to original, `is_active()` false.
- `patch_vtable<Fn>`: `p.orig` is non-null on success, null on failure.
- `patch_vtable<Fn>`: calling `p.orig(args)` inside the hook returns the same result as the unpatched call.
- `patch_vtable` revert then `apply()` again: virtual call redirects again, `is_active()` true; `p.orig` still valid.
- `patch_vtable` apply/revert/apply cycle 1,000 times: correct function called at every step, no corruption.
- `patch_vtable` calling `apply()` on already-active patch: returns false, logs error, original patch intact.
- `patch_instance_vtable`: patching one object does not affect a second object of the same class.
- `patch_instance_vtable`: multi-slot patch + revert cycle, all slots restored correctly.
- `patch_instance_vtable`: revert on already-reverted patch is a no-op, no crash.
- Fault injection: null vtable sym → `patch_vtable` returns inactive patch, `HP_ERR` logged.
- Fault injection: null method sym → `patch_vtable` returns inactive patch, `HP_ERR` logged.
- Fault injection: both syms null → `patch_vtable` returns inactive patch, no crash.
- Fault injection: unmapped vtable address → `patch_vtable` returns inactive patch, no crash.

**test_inline.cpp**
- All `InlinePatch` tests use `__attribute__((noinline))` targets and volatile function pointer reads.
- `patch_inline` apply: replacement called, returns sentinel value, `is_active()` true.
- `patch_inline` revert: original function called, returns original value, `is_active()` false.
- `patch_inline<Fn>`: `p.orig` is the bounce stub — calling it returns the original function's result.
- `patch_inline<Fn>` after revert: `p.orig` still callable (bounce stub is not freed).
- `patch_inline` revert then `apply()` again: replacement fires again, `is_active()` true.
- `patch_inline` apply/revert/apply cycle 1,000 times: bytes at target and return values correct at every step.
- `patch_inline` minimum-size guard: function shorter than 16 bytes → returns inactive patch, `HP_ERR` logged.
- `patch_inline` revert flushes icache: on aarch64, post-revert call executes original, not stale cache.
- Fault injection: unknown symbol → returns inactive patch, no crash.
- Fault injection: nullptr replacement → returns inactive patch, no crash.

**test_agent_context.cpp** ← new file
- `AgentContext` with all patches succeeding: `ok()` true, `error_message()` empty.
- `AgentContext` with one failing patch: `ok()` false, `error_message()` non-empty, contains failure reason.
- `AgentContext` with multiple failing patches: `ok()` false, all failures logged via `HP_ERR`, `error_message()` contains first failure.
- `AgentContext` with mix of passing and failing patches: all patches attempted (not short-circuited); passing patches are active, failing ones are not.
- `AgentContext` destructor reverts all active patches when `!ok()`: after destruction, all patched functions restored.
- `AgentContext` destructor reverts all active patches when `ok()`: same — destructor always reverts.
- `AgentContext::patch_vtable<Fn>` returns reference: `p.orig` is non-null and callable.
- `AgentContext::patch_vtable<Fn>` type-safety: `static_assert` fires for non-function-pointer replacement (compile-time test, verified in comments).
- Two sequential `AgentContext` objects in the same scope: second applies its patches cleanly after first is destroyed.
- `AgentContext` with zero patches: `ok()` true, `error_message()` empty, destruction is a no-op.

**test_logging.cpp**
- `HP_USE_SPDLOG` on: `hp::init_logging()` creates the `"hotpatch"` logger; calling it twice is a no-op (no crash, no duplicate logger).
- `HOTPATCH_LOG=debug` env var: `hp::init_logging()` sets level to debug; `HP_DBG` messages are emitted.
- `HOTPATCH_LOG=error` env var: `HP_INFO` and `HP_DBG` messages are suppressed.
- `HOTPATCH_LOG=trace` env var: trace-level messages emitted, debug+info also emitted.
- Agent options `"verbose"` overrides env var `HOTPATCH_LOG=error` to produce debug output.
- Agent options `"quiet"` suppresses info and debug output.
- `log_patch_inventory()` with no active patches emits "0 active patches".
- `log_patch_inventory()` after `patch_vtable` emits one entry with correct symbol name and addresses.
- `log_patch_inventory()` after `patch_inline` emits one entry with correct symbol and address.
- `log_patch_inventory()` after revert marks entry as inactive (or omits it).
- Patch registry: registering 64 patches (max) succeeds; registering 65th logs error but does not crash.
- Patch registry: after revert, slot is freed and can be reused by next apply.

**test_robustness.cpp**
- All public functions called with null/invalid inputs: none crash, all return defined error values.
- `find_symbol` matches many images, none contain symbol: returns nullptr, ASan-clean.
- `make_writable` + `restore_protection` round-trip 10,000 times: no leak, no crash.
- `patch_vtable` 10,000 apply+revert cycles: final vtable entry matches original.
- `patch_inline` 10,000 apply+revert cycles: final bytes at target match original.
- `patch_instance_vtable` on 1,000 objects simultaneously: all independent, each revert correct.
- `patch_vtable` then `patch_inline` then revert both in reverse: no interference.
- `patch_vtable` then `patch_inline` then revert in same order: no interference.
- `AgentContext` with 64 patches (max): all applied and reverted cleanly.

### 5b. Concurrency tests (test_robustness.cpp agent section, JVM-mode)

`test_robustness.cpp` compiles to both standalone and agent modes (like other test files). The following tests are in the `#ifdef HOTPATCH_TEST_AGENT` section and require a live JVM:

- 8 threads call patched virtual function concurrently; control thread applies+reverts 100 times with 1 ms sleep. After final `revert()` + `pthread_barrier_wait`, all threads observe only original results. No crash, no torn reads.
- `find_symbol` from 16 concurrent threads for same symbol: all receive same non-null address, no torn cache writes.
- `AgentContext` `revert_all()` called from VMDeath while 4 threads are still calling patched functions: no SIGSEGV, no incorrect results after revert completes.

### 5c. JVM integration tests (agent-mode)

**test_vtable.cpp (agent section)**
- All vtable slots defined in test agent's local array resolve on JDK 21 and JDK 24: none return -1.
- `patch_vtable` on `AsyncExceptionHandshake::do_thread`: JVMTI `StopThread` injection confirms intercept fires.
- `patch_vtable` revert on live JVM: subsequent calls reach original function, no crash.

**test_inline.cpp (agent section)**
- `patch_inline` on `os::javaTimeMillis`: replacement returns sentinel; revert restores normal values.
- Bounce stub: replacement adds delta, calls through, result is `original + delta`.
- `patch_inline` revert on live JVM: subsequent calls return real time values, no crash.

**test_agent_context.cpp (agent section)**
- `AgentContext` with one vtable + one inline patch, both succeed: `ok()` true, both intercepts fire.
- `AgentContext` with deliberately bad symbol: `ok()` false, `error_message()` non-empty, good patch reverted by destructor.
- `AgentContext` `revert_all()` called from JVMTI VMDeath: all patched functions restored before JVM exits.

**test_logging.cpp (agent section)**
- `log_patch_inventory()` called after `AgentContext` construction: output contains all applied patches with correct symbols and addresses.
- `HOTPATCH_LOG=trace` env var: symbol scan trace messages appear in stderr (verified by grep on captured output).

**test_agent.cpp (agent-mode only)**
- Full lifecycle: construct `AgentContext`, register patches, check `ok()`, `revert_all()` called from JVMTI VMDeath: no errors.
- `AgentContext::natives()` registers JNI methods: Java code can call the registered native after `ok()`.
- Deferred patching from VMInit callback: `patch_vtable` called inside JVMTI VMInit fires correctly; `ok()` reflects result; VMDeath reverts cleanly.
- `patch_vtable` `orig` called from within the hook on a live JVM: returns correct original result, no crash.

### 5d. Multi-JDK tests (CI only)

Each CI job runs agent-mode tests against **JDK 21 and JDK 24** (`distribution: temurin`). `patch_vtable` must resolve slot ≥ 0 for every slot on both versions. Slot numbers are logged at info level and visible in CI output for cross-version comparison.

---

## 6. CI matrix

File: `.github/workflows/hotpatch-tests.yml`

| Job name | Runner | Arch | JDKs tested |
|---|---|---|---|
| `macos-arm64` | `macos-latest` | aarch64 | Temurin 21, Temurin 24 |
| `linux-x64` | `ubuntu-latest` | x86_64 | Temurin 21, Temurin 24 |
| `linux-arm64` | `ubuntu-24.04-arm` | aarch64 | Temurin 21, Temurin 24 |

Each job installs **both JDK 21 and JDK 24** sequentially (two `actions/setup-java` steps) and runs agent-mode tests against each. Total: 3 jobs × 2 JDKs = 6 JVM test runs. Steps per job:
1. `actions/checkout`
2. `actions/setup-java` with JDK 21 (`distribution: temurin`)
3. Install build deps (`apt`: `cmake`, `ninja-build`, `g++`; macOS: `cmake` via Homebrew)
4. `cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo` in `hotpatch/`
5. `cmake --build build` — builds all test targets
6. `ctest --test-dir build -L standalone --output-on-failure` — standalone tests
7. `cmake -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DHP_SANITIZE=ON` + build + ctest — Linux: ASan+UBSan; macOS: UBSan only
8. `ctest --test-dir build -L agent --output-on-failure` — agent-mode tests with JDK 21
9. `actions/setup-java` with JDK 24 (`distribution: temurin`)
10. `ctest --test-dir build -L agent --output-on-failure` — agent-mode tests with JDK 24 (reuses same build)

`hotpatch_test.cpp` and the old `make -C hotpatch check` step are removed in the same PR as the new suite going green.

---

## 7. Build system

`hotpatch/CMakeLists.txt`:
- `cmake_minimum_required(VERSION 3.21)` — supports `FetchContent_MakeAvailable`
- `FetchContent_Declare(spdlog GIT_REPOSITORY ... GIT_TAG v1.14.1)` + `FetchContent_MakeAvailable(spdlog)`
- `FetchContent_Declare(doctest GIT_REPOSITORY ... GIT_TAG v2.4.11)` + `FetchContent_MakeAvailable(doctest)`
- `find_package(JNI REQUIRED)` for JVMTI headers
- Option `HP_SANITIZE` (default OFF): adds `-fsanitize=address,undefined` on Linux, `-fsanitize=undefined` on macOS
- Option `HP_USE_SPDLOG` (default ON when building via CMake): passes `-DHP_USE_SPDLOG` to all targets
- Targets: `hotpatch_standalone_tests` (standalone no-JVM), `hotpatch_standalone_tests_asan`, `hotpatch_agent_tests` (agent .so/.dylib), `hotpatch_bench`
- CTest labels: `standalone` for no-JVM tests, `agent` for agent-mode tests

Experiments keep `common.mk`. Each experiment can optionally add a `CMakeLists.txt` that does `find_package(hotpatch)` or simply `target_include_directories(... hotpatch/)`.

`hotpatch/tests/Makefile` is kept as a fallback for developers who cannot use CMake, using vendored `doctest.h` and no spdlog (fprintf backend only).

---

## 8. Documentation

### 8a. In-header doc-comments (`hotpatch.h`)

Every public function, struct, and macro gets a doc-comment block. Format: one-line summary, `@param`/`@return`/`@note`, `Platform:` note where behaviour differs, minimal self-contained example showing the happy path. Required for all of: `find_symbol`, `make_writable`, `restore_protection`, `VtableSlot` (each field), `scan_vtable_base`, `patch_vtable`, `patch_inline`, `patch_instance_vtable`, `VtablePatch` (class + each member), `InlinePatch` (class + each member), `InstanceVtablePatch` (class + each member), `AgentContext` (class + each method), `clear_symbol_cache`, `init_logging`, `log_patch_inventory`.

Doc-comment quality requirements:
- **One-line summary** is a complete sentence describing what the function does, not what it is called.
- **`@param`** for every parameter with non-obvious semantics; omit for self-evident ones.
- **`@return`** documents every possible return value including error cases.
- **`@note`** for any subtle invariant, ordering requirement, or thread-safety caveat.
- **Platform:** note when behaviour differs between macOS and Linux, or between aarch64 and x86_64.
- **Example** is ≤ 10 lines, compiles as-is (no ellipsis), shows a realistic usage including error check.

### 8b. `hotpatch/HACKING.md` — contributor guide

Sections:
- **Architecture overview**: one-page description of the header's internal sections and their responsibilities, with a diagram showing data flow from `patch_vtable` call to vtable write.
- **Platform branch strategy**: why `vm_protect` on Apple Silicon (PPL), why `mprotect` suffices on Linux, why `__clear_cache` is needed on aarch64.
- **Adding a new agent**: step-by-step with a complete skeleton showing `VtableSlot` definition, `AgentContext` usage, and how to verify with `HOTPATCH_LOG=debug`.
- **Adding a new architecture**: checklist — trampoline bytes, icache flush call, `make_writable` syscall, CI runner.
- **Running tests locally**: exact CMake commands for all three build modes (normal, ASan, agent).
- **Symbol cache internals**: FNV-1a hash, open addressing, not-found sentinel, thread-safety model.
- **Patch registry internals**: fixed array, spinlock, `PatchRecord` fields, lifetime rules.
- **Known limitations**: bounce stub size, 64-patch limit, no Windows, signal-handler constraints.

### 8c. `hotpatch/README.md` — agent author onboarding

Sections:
- **What this is**: one paragraph — JVMTI vtable/inline patching framework, single header, no build system required.
- **Quick-start**: complete ≤40-line agent that uses `AgentContext`, checks `ok()`, and prints `error_message()` on failure. No omitted lines.
- **Patch types**: table with three rows (`patch_vtable`, `patch_inline`, `patch_instance_vtable`), use-case, and one-line example each.
- **How to find symbol names**: `nm -D libjvm.so | c++filt`, explain vtable vs method symbol naming.
- **Error handling**: explain `ok()` + `error_message()` + RAII revert, with example `if (!ctx.ok())` block.
- **Logging configuration**: `HOTPATCH_LOG` env var values, agent options string (`verbose`, `quiet`, `trace`), structured output format.
- **Platform notes**: macOS PPL requirement, Linux aarch64 icache, x86_64 trampoline size.
- **Building**: CMake (`cmake -B build && cmake --build build`) vs `common.mk` (`make`), when each is appropriate.

### 8d. Root `README.md` — framework section

Add a **Framework: `hotpatch/`** section above the experiments table. Contents: one-paragraph summary, links to `hotpatch/README.md` and `hotpatch/HACKING.md`, one-line description of what makes this different from plain JVMTI (no JVM recompile, works on release builds, single header).

---

## 9. What does NOT change

- Experiments that `#include "hotpatch.h"` without `HP_USE_SPDLOG` get the existing fprintf backend — no new dependency, no build system change required.
- `hotpatch_bench.cpp` is updated to remove `slot_descriptors.h` and use a local slot array.
- `slot_descriptors.h` and `hotpatch/slots/` are **deleted**.
- All 11 experiments that include `slot_descriptors.h` are updated to define their vtable slots inline and drop `expected_slot`: `thread-namer`, `thread-hider`, `gc-disabler`, `gc-toggle`, `tty-hijack`, `safepoint-logger`, `structured-jvm-log-bridge`, `heap-watermark-cmd`, `heap-watermark-hooks`, `heap-dumper-sanitizer`, `suspend-immunity`. This is a mechanical per-experiment change.
