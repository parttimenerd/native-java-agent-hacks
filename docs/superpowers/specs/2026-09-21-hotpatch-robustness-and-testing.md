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
- The public API surface is unchanged except `VtableSlot` loses `expected_slot` (see §3): `find_symbol`, `make_writable`, `VtableSlot`, `find_vtable_slot`, `VtablePatch`, `InstanceVtablePatch`, `InlinePatch`, `AgentContext`, `clear_symbol_cache`.

---

## 2. Logging

### 2a. Two-backend design

`hotpatch.h` supports two logging backends selected at compile time:

**Backend 1 (default): fprintf to stderr**
Used when `HP_USE_SPDLOG` is not defined. Same `HP_ERR`/`HP_INFO`/`HP_DBG` macros as today. Zero dependencies, works in any build. Log level controlled by `hp::g_log_level` (0=errors, 1=info, 2=debug).

**Backend 2: spdlog**
Activated by `#define HP_USE_SPDLOG` before including `hotpatch.h`. Requires spdlog headers to be on the include path (provided by the CMake build). Uses a dedicated `"hotpatch"` logger. `HP_ERR`/`HP_INFO`/`HP_DBG` macros are redefined to call `spdlog::get("hotpatch")->error/info/debug(...)` — so all call sites in `hotpatch.h` are unchanged; only the macro definitions differ.

The logger is initialised once in `hp::init_logging()`, called automatically by `AgentContext::init()` and also available for standalone use. It must not be initialised more than once (guarded by `std::once_flag`).

### 2b. Log level control

Level is resolved in this priority order (highest wins):

1. **`HOTPATCH_LOG` environment variable** — values: `error`, `warn`, `info`, `debug`, `trace`. Read once at first `hp::init_logging()` call.
2. **Agent options string** — `quiet` → error, `verbose` → debug, `trace` → trace. Passed to `hp::parse_log_level(options)` in `Agent_OnLoad`.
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
- `AgentContext` VMDeath: patches reverted, on_death callbacks fired
- Slot auto-recovery: old slot → new slot (already logged today, stays at info)

**debug**
- `find_symbol` cache hit: symbol name, address, lookup time in ns
- `find_symbol` cache miss: symbol name, library scanned, scan time in µs
- `find_vtable_slot` fast-path confirmation: slot, address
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

`AgentContext` calls this automatically after `commit()`. Also callable from signal handlers or debug tools.

To support this, `hotpatch.h` maintains a process-global patch registry (`detail::g_patch_registry`) — a fixed-size array of `PatchRecord` structs (max 64 entries, same as current `AgentContext` limit) recording type, addresses, description, and active state. `VtablePatch::apply` and `InlinePatch::apply` register on apply; `revert()` marks the entry inactive. Thread-safe via a `pthread_spinlock_t`.

---

## 3. Robustness improvements to `hotpatch.h`

Beyond tests, the header itself gets these hardening changes:

- **`VtableSlot` simplification**: remove `expected_slot` field entirely. `find_vtable_slot` always performs a full scan — slot numbers change between JDK versions anyway, the scan costs ~75 ns worst case (negligible), and a stale hardcoded slot is a silent correctness bug. `VtableSlot` becomes `{ lib, vtable_sym, method_sym, description }`. Each agent defines its own `VtableSlot` constants inline; `slot_descriptors.h` and `hotpatch/slots/` are deleted. All existing experiments are updated to define their slots locally.

- **`find_symbol` null guard**: if `lib_substr` or `sym_name` is null, return nullptr immediately with an error log (currently UB).
- **`scan_vtable_base` readable-page guard**: before scanning, verify `base` points to readable memory using `mincore` (Linux) or `vm_region` (macOS). If not readable, return -1 with error. This prevents SIGSEGV on a corrupt vtable pointer.
- **`InlinePatch` minimum-size guard**: before overwriting, verify the target function is at least 16 bytes by checking there is no `RET`/`BLR`/`BR` instruction in the first 16 bytes on aarch64, or `RET`/`JMP` in the first 12 bytes on x86_64. If the function is too short, return false with a clear error.
- **`VtablePatch` double-apply guard**: if `apply()` is called on an already-active patch, log an error and return false rather than silently overwriting `orig_fn`.
- **`AgentContext::patch` type safety**: the template `patch<Fn>()` method now `static_assert`s that `Fn` is a function pointer type, giving a readable compile error instead of a silent cast.
- **`make_writable` alignment**: currently assumes callers pass page-aligned addresses. Add explicit page-alignment rounding internally so callers don't need to know the page size.
- **`InlinePatch` icache coherency**: after revert, flush the icache for the restored bytes (currently only flushed on apply).

---

## 4. Test structure

```
hotpatch/
  hotpatch.h               ← single header, unchanged API + robustness hardening
  slot_descriptors.h       ← unchanged
  slots/                   ← unchanged
  CMakeLists.txt           ← NEW: builds tests + bench, FetchContent for spdlog + doctest
  hotpatch_bench.cpp       ← unchanged
  hotpatch_test.cpp        ← retired; deleted in same PR as new suite going green

  tests/
    doctest.h              ← vendored fallback (used when building without CMake)
    test_platform.cpp
    test_symbol.cpp
    test_vtable.cpp
    test_inline.cpp
    test_robustness.cpp
    test_logging.cpp       ← NEW: log level resolution, env var, structured output
    test_agent.cpp
    Makefile               ← fallback for non-CMake builds (uses vendored doctest.h)
```

`hotpatch/CMakeLists.txt` uses `FetchContent` to pull:
- `spdlog` (pinned tag, e.g. `v1.14.1`)
- `doctest` (pinned tag, e.g. `v2.4.11`)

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
- `restore_protection` correctness: after restoring to read-only, verify protection via `/proc/self/maps` (Linux) or `vm_region` (macOS). Signal-based fault tests are avoided (break under ASan).
- `write_ptr_atomic` writes a pointer-sized value; value is readable immediately after.
- Fault injection: `make_writable(nullptr, 64)` returns false, no crash.
- Fault injection: `make_writable` on an unmapped address returns false, no crash.
- `make_writable` with an unaligned address: internally rounds to page boundary, succeeds.

**test_symbol.cpp**
- `find_symbol` finds `printf` in `libSystem`/`libc` using the well-known path substring.
- Wrong lib substring returns nullptr.
- Correct lib substring, nonexistent symbol name returns nullptr.
- Cache hit: second call < 100 ns (timed with `clock_gettime`).
- `clear_symbol_cache` causes re-scan (verified by timing).
- Fault injection: `find_symbol(nullptr, "printf")` returns nullptr, no crash.
- Fault injection: `find_symbol("libc", nullptr)` returns nullptr, no crash.

**test_vtable.cpp**
- All 13 existing `scan_vtable_base` tests migrated verbatim (minus any `expected_slot` fast-path tests — always-scan means no fast path).
- `scan_vtable_base` with `base` pointing to an unreadable page: returns -1, no crash (tests new readable-page guard).
- `VtablePatch::apply` on a synthetic C++ object: virtual call redirects to replacement.
- `VtablePatch::revert`: virtual call returns to original.
- `VtablePatch` double-apply: second `apply()` call returns false, first patch intact.
- `InstanceVtablePatch`: patching one object does not affect a second object of the same class.
- `InstanceVtablePatch`: multi-slot patch + revert cycle, verified clean.
- Fault injection: null vtable/method sym returns -1.
- Fault injection: unmapped vtable address returns false.

**test_inline.cpp**
- All `InlinePatch` tests use `__attribute__((noinline))` targets and volatile function pointer reads.
- Apply + verify replacement value.
- Revert + verify original value.
- Bounce stub: call through returns original result.
- Apply/revert cycle 1,000 times: final bytes match original.
- `InlinePatch` minimum-size guard: a function shorter than 16 bytes returns false with a clear error.
- Fault injection: unknown symbol returns false; nullptr returns false.

**test_logging.cpp**
- `HP_USE_SPDLOG` on: `hp::init_logging()` creates the `"hotpatch"` logger; calling it twice is a no-op (no crash, no duplicate logger).
- `HOTPATCH_LOG=debug` env var: `hp::init_logging()` sets level to debug; `HP_DBG` messages are emitted.
- `HOTPATCH_LOG=error` env var: `HP_INFO` and `HP_DBG` messages are suppressed.
- Agent options `"verbose"` overrides env var `HOTPATCH_LOG=error` to produce debug output.
- `log_patch_inventory()` with no active patches emits "0 active patches".
- `log_patch_inventory()` after `VtablePatch::apply` emits one entry with correct symbol name and addresses.
- Patch registry: registering 64 patches (max) succeeds; registering 65th logs error but does not crash.

**test_robustness.cpp**
- All public functions called with null/invalid inputs: none crash, all return defined error values.
- `find_symbol` matches many images, none contain symbol: nullptr, ASan-clean.
- `scan_vtable_base` with all-zeros page: -1, no crash.
- `scan_vtable_base` with all-ones page: -1, no crash.
- `make_writable` + `restore_protection` round-trip: protection flags correct after restore.
- `VtablePatch` 10,000 apply+revert cycles: final bytes match original.
- `InlinePatch` 10,000 apply+revert cycles: final bytes match saved original.
- `InstanceVtablePatch` on 1,000 objects simultaneously: independent, revert correct for each.

### 5b. Robustness tests (JVM-mode, test_robustness.cpp agent section)

- 8 threads call patched virtual function; control thread applies+reverts 100 times with 1 ms sleep. After final `revert()` + `pthread_barrier_wait`, all threads observe only original results. No crash.
- `find_symbol` from 16 concurrent threads for same symbol: all receive same non-null address, no torn cache writes.

### 5c. JVM integration tests (agent-mode)

**test_vtable.cpp (agent section)**
- All 27 slots in agents' local slot arrays resolve on JDK 21 and JDK 24; none return -1.
- `VtablePatch` on `AsyncExceptionHandshake::do_thread`: JVMTI `StopThread` injection confirms intercept fires.

**test_inline.cpp (agent section)**
- `InlinePatch` on `os::javaTimeMillis`: replacement returns sentinel; revert restores normal values.
- Bounce stub: replacement adds delta, calls through, result is `original + delta`.

**test_logging.cpp (agent section)**
- `log_patch_inventory()` called after `AgentContext::commit()`: output contains all applied patches with correct symbols and addresses.
- `HOTPATCH_LOG=trace` env var: symbol scan trace messages appear in output (verified by grep).

**test_agent.cpp (agent-mode only)**
- `AgentContext` init + patch + commit + revert_all: no errors.
- `on_death` fires after `revert_all` (ordering flag).
- Two sequential init/patch/revert cycles in same `Agent_OnLoad`: both succeed.

### 5d. Multi-JDK tests (CI only)

Each CI job runs agent-mode tests against **JDK 21 and JDK 24** (`distribution: temurin`). `find_vtable_slot` must return ≥ 0 for every slot on both versions. Auto-recovered slots are logged and visible in CI output.

---

## 6. CI matrix

File: `.github/workflows/hotpatch-tests.yml`

| Job name | Runner | Arch | JDKs tested |
|---|---|---|---|
| `macos-arm64` | `macos-latest` | aarch64 | Temurin 21, Temurin 24 |
| `linux-x64` | `ubuntu-latest` | x86_64 | Temurin 21, Temurin 24 |
| `linux-arm64` | `ubuntu-24.04-arm` | aarch64 | Temurin 21, Temurin 24 |

Each job steps:
1. `actions/checkout`
2. `actions/setup-java` (matrix over JDK 21 and 24, `distribution: temurin`)
3. Install build deps (`apt`: `cmake`, `ninja-build`, `g++`; macOS: `cmake` via Homebrew)
4. `cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo` in `hotpatch/`
5. `cmake --build build` — builds all test targets
6. `ctest --test-dir build --output-on-failure` — runs standalone tests (CTest wraps each test binary)
7. `cmake -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DHP_SANITIZE=ON` + build + ctest — Linux: ASan+UBSan; macOS: UBSan only
8. `ctest --test-dir build -L agent` — runs agent-mode tests via `java -agentpath:…`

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
- Targets: `hotpatch_tests` (standalone), `hotpatch_tests_asan`, `hotpatch_agent` (agent .so/.dylib), `hotpatch_bench`
- CTest labels: `standalone` for no-JVM tests, `agent` for agent-mode tests

Experiments keep `common.mk`. Each experiment can optionally add a `CMakeLists.txt` that does `find_package(hotpatch)` or simply `target_include_directories(... hotpatch/)`.

`hotpatch/tests/Makefile` is kept as a fallback for developers who cannot use CMake, using vendored `doctest.h` and no spdlog (fprintf backend only).

---

## 8. Documentation

### 8a. In-header doc-comments (`hotpatch.h`)

Every public function, struct, and macro gets a doc-comment block. Format: one-line summary, `@param`/`@return`, `Platform:` note, minimal example. Required for: `find_symbol`, `make_writable`, `restore_protection`, `make_text_writable`, `VtableSlot` fields, `scan_vtable_base`, `find_vtable_slot`, `VtablePatch`, `InstanceVtablePatch`, `InlinePatch`, `AgentContext`, `clear_symbol_cache`, `init_logging`, `log_patch_inventory`.

### 8b. `hotpatch/HACKING.md` — contributor guide

Sections: architecture overview, platform branch strategy (why `vm_protect` on Apple Silicon), adding a new slot descriptor (step-by-step), adding a new architecture (checklist), running tests locally (exact CMake commands), symbol cache internals, patch registry internals, known limitations.

### 8c. `hotpatch/README.md` — agent author onboarding

Sections: what this is (one paragraph), quick-start (~30-line complete agent using `AgentContext`), patch types table, finding slot numbers, logging configuration (env var + options string), platform notes, building with CMake vs `common.mk`.

### 8d. Root `README.md` — framework section

Add a **Framework: `hotpatch/`** section above the experiments table linking to `hotpatch/README.md` and `hotpatch/HACKING.md`.

---

## 9. What does NOT change

- `hotpatch.h` public API is fully backward-compatible except `VtableSlot` loses `expected_slot` (§3). All existing experiments are updated to define their vtable slots inline and drop the `expected_slot` field.
- Experiments that `#include "hotpatch.h"` without `HP_USE_SPDLOG` get the existing fprintf backend — no new dependency.
- `hotpatch_bench.cpp` is updated to remove `slot_descriptors.h` and iterate over its own local slot array instead of `hp::slots::ALL_SLOTS`.
- `slot_descriptors.h` and `hotpatch/slots/` are **deleted** — slot hints added no correctness value and are a maintenance liability.
