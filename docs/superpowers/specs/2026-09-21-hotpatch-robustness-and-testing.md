# hotpatch.h — Robustness, Testing & Cross-Platform Design

## Goal

Make `hotpatch.h` robust, well-tested, and seamlessly portable across macOS/aarch64, Linux/x86_64, and Linux/aarch64 — with the same source code and a CI matrix that exercises all three targets.

## Constraints

- `hotpatch.h` stays a **single header file** — no split into sub-headers. Simplicity of use is paramount.
- No Windows support.
- Target architectures: aarch64 (macOS + Linux) and x86_64 (Linux).
- C++17, no external runtime dependencies beyond the system SDK and JVMTI.
- doctest is the test framework (single-header drop-in).

---

## 1. Header organisation (internal)

`hotpatch.h` stays one file but its internal structure is tightened:

- Each logical section is clearly delimited with a comment banner and a section number.
- All platform branches (`#ifdef __APPLE__` / `#ifdef __aarch64__` / etc.) are confined to named `inline` helpers, never scattered inside higher-level logic. E.g. `detail::platform_make_writable()`, `detail::platform_icache_flush()`, `detail::platform_alloc_exec_page()`, `detail::platform_free_exec_page()`.
- `find_symbol` macOS and ELF branches remain in the same file but are cleanly separated by a single `#ifdef __APPLE__` block with no nested platform ifdefs inside each branch.
- The public API surface is unchanged: `find_symbol`, `make_writable`, `VtableSlot`, `find_vtable_slot`, `VtablePatch`, `InstanceVtablePatch`, `InlinePatch`, `AgentContext`, `clear_symbol_cache`.

---

## 2. Test structure

```
hotpatch/
  hotpatch.h               ← single header, unchanged API
  slot_descriptors.h       ← unchanged
  slots/                   ← unchanged

  tests/
    doctest.h              ← doctest single-header (vendored, pinned version)
    test_platform.cpp      ← make_writable / restore_protection / write_ptr_atomic
    test_symbol.cpp        ← find_symbol, cache hit/miss, clear_symbol_cache
    test_vtable.cpp        ← scan_vtable_base, VtablePatch, InstanceVtablePatch (synthetic)
    test_inline.cpp        ← InlinePatch on synthetic local functions (no JVM);
                              +JVM-mode: real libjvm symbol redirect + revert
    test_robustness.cpp    ← fault injection, stress, adversarial inputs (see §3)
    test_agent.cpp         ← AgentContext lifecycle (JVM-mode only)
    Makefile               ← builds standalone binaries + agent .dylib/.so per file

  hotpatch_bench.cpp       ← unchanged
  Makefile                 ← updated to delegate to tests/Makefile
```

Each `test_*.cpp` (except `test_agent.cpp`) compiles to:
1. **Standalone binary** — `#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN`, no JVM required, runs all JVM-independent test cases.
2. **Agent library** — compiled with `-DHOTPATCH_TEST_AGENT`; `Agent_OnLoad` calls `doctest::Context().run()` and returns `JNI_ERR` if any tests fail, so `java` exits non-zero and CI fails.

`test_agent.cpp` is agent-only (no standalone mode).

The existing `hotpatch_test.cpp` is **retired** — its 21 tests are redistributed into the new files.

---

## 3. Test coverage

### 3a. Unit tests (no JVM, standalone)

**test_platform.cpp**
- `make_writable` on a stack page: write succeeds, value readable after write.
- `make_writable` on a read-only page (mmap'd `PROT_READ`): write succeeds after call.
- `restore_protection` returns the page to its original protection; write after restore faults (tested via `SIGBUS`/`SIGSEGV` handler in the test).
- `write_ptr_atomic` writes a pointer-sized value atomically.
- Fault injection: `make_writable(nullptr, 64)` returns false, no crash.
- Fault injection: `make_writable` on an unmapped address returns false, no crash.

**test_symbol.cpp**
- `find_symbol` finds a known symbol in the test binary itself (e.g. a `__attribute__((visibility("default")))` function defined in the test).
- `find_symbol` with a wrong lib substring returns nullptr, logs error.
- `find_symbol` with a nonexistent symbol name returns nullptr.
- Cache hit: second call for same (lib, sym) returns same pointer, cost < 100 ns (timed).
- `clear_symbol_cache` causes the next call to re-scan (verified by timing).
- Fault injection: `find_symbol(nullptr, "foo")` does not crash.
- Fault injection: `find_symbol("lib", nullptr)` does not crash.

**test_vtable.cpp**
- All 13 existing `scan_vtable_base` tests migrated from `hotpatch_test.cpp`.
- `VtablePatch::apply` on a synthetic C++ vtable: virtual call redirects to replacement.
- `VtablePatch::revert`: virtual call returns to original after revert.
- `InstanceVtablePatch`: patching one object does not affect a second object of the same class.
- `InstanceVtablePatch`: multi-slot patch + revert cycle, verified clean.
- Fault injection: `find_vtable_slot` with null vtable sym returns -1.
- Fault injection: `find_vtable_slot` with null method sym returns -1.
- Fault injection: `VtablePatch::apply` with an unmapped vtable address returns false.

**test_inline.cpp**
- Define a plain C function `int target_fn(int x) { return x * 2; }` in the test binary.
- `InlinePatch::apply` redirects it to `int replacement_fn(int x) { return x + 1000; }`.
- Verify the call returns the replacement value.
- `InlinePatch::revert`: call returns original value again.
- `InlinePatch` with `with_bounce=true`: bounce stub callable, returns original result.
- Apply/revert cycle 1000 times on the same function: no corruption.
- Fault injection: `InlinePatch::apply` with unknown symbol returns false.
- Fault injection: `InlinePatch::apply` on nullptr returns false.

### 3b. Robustness tests (test_robustness.cpp, no JVM)

**Fault injection**
- All public functions called with every combination of null/invalid inputs; none must crash (SIGSEGV/SIGBUS), all must return a defined error value and emit an `HP_ERR` log.
- `find_symbol` called with a lib substring that matches many images but none contain the symbol: returns nullptr, no memory leak (valgrind/ASan clean).
- `scan_vtable_base` with `base` pointing to a page that is readable but has unexpected content (e.g. all-zeros, all-ones): returns -1, no crash.
- `make_writable` on a valid address immediately followed by `restore_protection`: page ends up with original protection (verified by attempting a write afterwards).

**Stress / patch lifecycle**
- `VtablePatch` apply+revert cycled 10,000 times on the same vtable slot: final state matches original.
- `InlinePatch` apply+revert cycled 10,000 times on the same function: final bytes match original saved bytes.
- `InstanceVtablePatch` on 1,000 separate objects simultaneously: each object's vtable is independent, revert restores each correctly.

**Concurrent stress (JVM-mode, test_robustness.cpp agent section)**
- 8 threads call the patched virtual function continuously while a control thread applies and reverts the patch 100 times. No crash, no incorrect results once patch is reverted.
- `find_symbol` called concurrently from 16 threads for the same symbol: all return the same address, cache is consistent (no torn write).

### 3c. JVM integration tests (agent-mode)

**test_vtable.cpp (agent section)**
- `find_vtable_slot` resolves all 27 slots in `ALL_SLOTS[]`; none return -1.
- `find_vtable_slot` with a deliberately wrong `expected_slot` auto-recovers to the real slot.
- `VtablePatch` on `AsyncExceptionHandshake::do_thread`: verify intercept fires (matches `exception-suppressor` experiment).

**test_inline.cpp (agent section)**
- `InlinePatch` on a real libjvm symbol (e.g. `os::javaTimeMillis`): replacement called, returns modified value, revert restores original behaviour.
- Bounce stub: replacement calls through to original via bounce, result is original + delta.

**test_agent.cpp (agent-mode only)**
- `AgentContext::init` + `patch` + `commit` + `revert_all` lifecycle: no leaks, all patches applied and reverted in correct order.
- `on_death` callback fires at VMDeath, after `revert_all`.
- Two `AgentContext` instances in the same agent (defensive: should not be needed but must not corrupt each other).

### 3d. Multi-JDK tests (CI only)

Each CI job runs the agent-mode tests against **JDK 21 and JDK 25** using `actions/setup-java` with `distribution: temurin`. The `expected_slot` values in `ALL_SLOTS[]` are calibrated for JDK 25; on JDK 21 and 24 some slots will drift and auto-recovery must kick in. The test asserts `find_vtable_slot` succeeds (≥ 0) for all slots on both versions, and logs which slots auto-recovered.

---

## 4. CI matrix

File: `.github/workflows/hotpatch-tests.yml`

| Job name | Runner | Arch | JDKs tested |
|---|---|---|---|
| `macos-arm64` | `macos-latest` | aarch64 | Temurin 21, Temurin 24 |
| `linux-x64` | `ubuntu-latest` | x86_64 | Temurin 21, Temurin 24 |
| `linux-arm64` | `ubuntu-24.04-arm` | aarch64 | Temurin 21, Temurin 24 |

Each job steps:
1. `actions/checkout`
2. `actions/setup-java` (matrix over JDK 21 and 25, `distribution: temurin`)
3. Install build deps (`apt`: `g++`, `make`; already present on macOS runners)
4. `make -C hotpatch/tests standalone` — build + run all standalone (no-JVM) test binaries; fail fast on any non-zero exit
5. `make -C hotpatch/tests agent` — build all agent `.so`/`.dylib`
6. `make -C hotpatch/tests agent-test` — run agent-mode tests via `java -agentpath:…`; fail on non-zero exit or `[FAIL]` in output
7. `make -C hotpatch check` — existing `hotpatch_test` + bench smoke (retained for backward compat)

ASan build: the standalone tests are also compiled with `-fsanitize=address,undefined` on Linux jobs, run as a separate step. macOS ASan is skipped (interaction with `vm_protect` is unreliable under ASan).

---

## 5. Build system

`hotpatch/tests/Makefile` targets:
- `standalone` — compile and run `test_platform`, `test_symbol`, `test_vtable`, `test_inline`, `test_robustness` as standalone binaries
- `standalone-asan` — same with `-fsanitize=address,undefined` (Linux only)
- `agent` — compile agent `.dylib`/`.so` for `test_vtable`, `test_inline`, `test_robustness`, `test_agent`
- `agent-test` — run each agent library against `java -agentpath:…`
- `all` — `standalone` + `agent`
- `clean`

`hotpatch/Makefile` gains a `tests` target that delegates to `hotpatch/tests/Makefile`.

---

## 6. What does NOT change

- `hotpatch.h` public API is fully backward-compatible. All existing experiments continue to compile and run unchanged.
- `slot_descriptors.h` and `hotpatch/slots/` are untouched.
- `hotpatch_bench.cpp` is untouched.
- The existing `hotpatch_test.cpp` is retired (its 21 tests redistributed into the new suite) but kept as a reference until the new suite is green.
