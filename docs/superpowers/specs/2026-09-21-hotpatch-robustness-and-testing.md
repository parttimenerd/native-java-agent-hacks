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
  hotpatch_test.cpp        ← retired; deleted in the same PR that makes all new tests green in CI
  Makefile                 ← updated to delegate to tests/Makefile
```

Each `test_*.cpp` (except `test_agent.cpp`) compiles to:
1. **Standalone binary** — `#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN`, no JVM required, runs all JVM-independent test cases.
2. **Agent library** — compiled with `-DHOTPATCH_TEST_AGENT`; `Agent_OnLoad` calls `doctest::Context().run()` and returns `JNI_ERR` if any tests fail, so `java` exits non-zero and CI fails.

`test_agent.cpp` is agent-only (no standalone mode).

The existing `hotpatch_test.cpp` is **retired** — its 21 tests are redistributed into the new files, and the file is deleted in the same PR that makes the new suite fully green in CI.

---

## 3. Test coverage

### 3a. Unit tests (no JVM, standalone)

**test_platform.cpp**
- `make_writable` on a stack-allocated page: write succeeds, value readable after write.
- `make_writable` on a `mmap(PROT_READ)`-only page: write succeeds after call.
- `restore_protection` correctness: after restoring to read-only, verify protection via `/proc/self/maps` (Linux) or `vm_region` (macOS) rather than signal-based fault catching. Signal-based fault tests are avoided because they break under ASan and require fragile `setjmp`/`longjmp` or subprocess mechanics.
- `write_ptr_atomic` writes a pointer-sized value; value is readable immediately after.
- Fault injection: `make_writable(nullptr, 64)` returns false, no crash.
- Fault injection: `make_writable` on an unmapped address (allocated then `munmap`'d) returns false, no crash.

**test_symbol.cpp**
- `find_symbol` finds a known exported symbol from `libSystem`/`libc` (e.g. `printf`), using the well-known library path substring `"libSystem"` on macOS and `"libc"` on Linux. This avoids relying on the test binary's own path which is not predictable across environments.
- `find_symbol` with a wrong lib substring (e.g. `"__nonexistent_lib__"`) returns nullptr.
- `find_symbol` with a correct lib substring but nonexistent symbol name returns nullptr.
- Cache hit: second call for same (lib, sym) returns the same pointer in < 100 ns (timed with `clock_gettime`).
- `clear_symbol_cache` causes the next call to re-scan (verified by observing timing > 1 µs after clear, vs < 100 ns before clear).
- Fault injection: `find_symbol(nullptr, "printf")` does not crash, returns nullptr.
- Fault injection: `find_symbol("libc", nullptr)` does not crash, returns nullptr.

**test_vtable.cpp**
- All 13 existing `scan_vtable_base` tests migrated verbatim from `hotpatch_test.cpp`.
- `VtablePatch::apply` on a synthetic C++ object: virtual call redirects to replacement.
- `VtablePatch::revert`: virtual call returns to original after revert.
- `InstanceVtablePatch`: patching one object does not affect a second object of the same class.
- `InstanceVtablePatch`: multi-slot patch + revert cycle, verified clean.
- Fault injection: `find_vtable_slot` with null vtable sym returns -1.
- Fault injection: `find_vtable_slot` with null method sym returns -1.
- Fault injection: `VtablePatch::apply` with an unmapped vtable address returns false.

**test_inline.cpp**
- Define `__attribute__((noinline)) int target_fn(int x) { return x * 2; }` in the test. The `noinline` attribute is mandatory — without it the compiler inlines the call at `-O2` and the test silently passes whether or not `InlinePatch` works. All calls go through a `volatile` function pointer to prevent the compiler from devirtualising or constant-folding the result.
- `InlinePatch::apply` redirects `target_fn` to `replacement_fn(int x) { return x + 1000; }`: verify call returns replacement value.
- `InlinePatch::revert`: verify call returns original value.
- `InlinePatch` with `with_bounce=true`: call through bounce stub returns original result.
- Apply/revert cycle 1,000 times on the same function: final bytes match saved original, call returns original value.
- Fault injection: `InlinePatch::apply` with unknown symbol name returns false.
- Fault injection: `InlinePatch::apply` with `fn_=nullptr` returns false.

### 3b. Robustness tests (test_robustness.cpp, no JVM)

**Fault injection**
- All public functions called with every combination of null/invalid inputs. None may crash (SIGSEGV/SIGBUS/abort). All must return a defined error value (`false`, `-1`, or `nullptr` as appropriate) and emit an `HP_ERR` log.
- `find_symbol` called with a lib substring that matches many images but none contain the target symbol: returns nullptr, no memory leak (verified ASan-clean on Linux).
- `scan_vtable_base` with `base` pointing to a readable page filled with all-zeros: returns -1, no crash.
- `scan_vtable_base` with `base` pointing to a readable page filled with all-ones (`0xFF...`): returns -1, no crash.
- `make_writable` immediately followed by `restore_protection`: protection flags verified via `/proc/self/maps` or `vm_region` after restore.

**Stress / patch lifecycle**
- `VtablePatch` apply+revert cycled 10,000 times on the same vtable slot: final vtable bytes match pre-patch state exactly.
- `InlinePatch` apply+revert cycled 10,000 times on the same `__attribute__((noinline))` function: final bytes match saved original exactly.
- `InstanceVtablePatch` applied to 1,000 separate objects simultaneously: each object's vtable is independently patched; revert on each restores it correctly; no cross-object corruption.

**Concurrent stress (JVM-mode, test_robustness.cpp agent section)**
- 8 threads call the patched virtual function in a tight loop. A control thread applies and reverts the patch 100 times with a 1 ms sleep between each cycle. Threads are permitted to see either the original or replacement result during the patch/revert window. After the final `revert()` call and a `pthread_barrier_wait` synchronisation point, all threads must observe only original results. No crash permitted at any point.
- `find_symbol` called concurrently from 16 threads for the same (lib, sym) pair: all threads must receive the same non-null address; no torn writes to the cache (verified by comparing all 16 results).

### 3c. JVM integration tests (agent-mode)

**test_vtable.cpp (agent section)**
- `find_vtable_slot` resolves all 27 slots in `ALL_SLOTS[]`; none return -1 on either JDK 21 or JDK 24.
- `find_vtable_slot` with a deliberately wrong `expected_slot` auto-recovers to the real slot and logs a warning.
- `VtablePatch` on `AsyncExceptionHandshake::do_thread`: a JVMTI `StopThread` injection confirms the interceptor fires before the exception reaches the target thread.

**test_inline.cpp (agent section)**
- `InlinePatch` on `os::javaTimeMillis` in libjvm: replacement returns a fixed sentinel value; verify the sentinel is observed; revert restores normal time values.
- Bounce stub: replacement adds a fixed delta then calls through the bounce stub to the original; verify result equals `original_millis + delta`.

**test_agent.cpp (agent-mode only)**
- `AgentContext::init` + `patch` + `commit` + `revert_all` lifecycle completes without error.
- `on_death` callback fires at VMDeath, and fires after `revert_all` (verified by ordering flag set in the callback).
- Two sequential `AgentContext` init/patch/revert cycles in the same `Agent_OnLoad`: second cycle succeeds, first cycle's patches are fully reverted before second begins.

### 3d. Multi-JDK tests (CI only)

Each CI job runs the agent-mode tests against **JDK 21 and JDK 24** using `actions/setup-java` with `distribution: temurin`. The `expected_slot` values in `ALL_SLOTS[]` are calibrated for JDK 25; on JDK 21 and JDK 24 some slots will drift and auto-recovery must kick in. The test asserts `find_vtable_slot` returns ≥ 0 for every slot on both JDK versions, and logs which slots auto-recovered so regressions are visible.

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
2. `actions/setup-java` (matrix over JDK 21 and 24, `distribution: temurin`)
3. Install build deps (`apt`: `g++`, `make`; already present on macOS runners)
4. `make -C hotpatch/tests standalone` — build + run all standalone (no-JVM) test binaries; fail fast on any non-zero exit
5. `make -C hotpatch/tests standalone-asan` — Linux only; rebuild with `-fsanitize=address,undefined` and run; macOS runs `-fsanitize=undefined` only (ASan is incompatible with `vm_protect`: ASan intercepts `mmap`/`mprotect` and maps shadow memory in ways that conflict with Mach `vm_protect` page remapping)
6. `make -C hotpatch/tests agent` — build all agent `.so`/`.dylib`
7. `make -C hotpatch/tests agent-test` — run agent-mode tests via `java -agentpath:…`; fail on non-zero exit or `[FAIL]` in output

Step 7 of the old `Makefile` (`make -C hotpatch check`, running the retired `hotpatch_test`) is removed from CI in the same PR that deletes `hotpatch_test.cpp`.

---

## 5. Build system

`hotpatch/tests/Makefile` targets:
- `standalone` — compile and run `test_platform`, `test_symbol`, `test_vtable`, `test_inline`, `test_robustness` as standalone binaries
- `standalone-asan` — Linux: rebuild with `-fsanitize=address,undefined`; macOS: rebuild with `-fsanitize=undefined` only
- `agent` — compile agent `.dylib`/`.so` for `test_vtable`, `test_inline`, `test_robustness`, `test_agent`
- `agent-test` — run each agent library against `java -agentpath:…`
- `all` — `standalone` + `agent`
- `clean`

`hotpatch/Makefile` gains a `tests` target that delegates to `hotpatch/tests/Makefile`.

---

## 7. Documentation

Three audiences, three artefacts. All written in the same PR as the code changes they document.

### 7a. In-header doc-comments (`hotpatch.h`)

Every public function, struct, and macro gets a doc-comment block immediately above its declaration. Format: a one-line summary, then `@param`, `@return`, a `Platform:` note where behaviour differs across OS/arch, and a minimal usage example. No doxygen required — plain `/* */` blocks readable directly in the source.

Specifically required for:
- `find_symbol` — document the lib_substr matching rule, leading-`_` stripping, cache behaviour, and what "private symbol" means vs `dlsym`
- `make_writable` / `restore_protection` / `make_text_writable` — document the Mach `vm_protect` vs `mprotect` split, and the critical note about NOT using `make_writable` for `__TEXT` patches on Apple Silicon
- `VtableSlot` struct fields — each field documented inline
- `scan_vtable_base` — document the `expected_slot=-1` scan-only mode, the null-skip behaviour, and the exclusive `max_scan` bound
- `find_vtable_slot` — document auto-recovery behaviour and the `expected_slot=-1` runtime-discovery mode
- `VtablePatch` — document the shared-vtable semantics (all instances affected), the `HP_ALLOW_RAW_SLOT` gate, and the revert contract
- `InstanceVtablePatch` — document copy-on-write semantics, per-object isolation, and the `prepare`/`patch_slot`/`commit` lifecycle
- `InlinePatch` — document the trampoline layout for both arches, the bounce stub allocation, the `make_text_writable` requirement, and the `noinline` requirement for test targets
- `AgentContext` — document the fluent builder pattern, the `commit()` / `revert_all()` contract, and `on_death` ordering guarantee
- `clear_symbol_cache` — document when to call it (after `dlopen`/`dlclose`, in tests)

### 7b. `hotpatch/HACKING.md` — contributor guide

Sections:

1. **Architecture overview** — one-paragraph description of each logical layer (symbol resolution → page protection → vtable scan → patch types → agent lifecycle) and how they compose.
2. **Platform branches** — explains the `#ifdef __APPLE__` / arch split strategy: all branches go through named `detail::platform_*` helpers; no raw `#ifdef` inside business logic. Explains why macOS needs `vm_protect` instead of `mprotect` (Apple Silicon PPL).
3. **Adding a new slot descriptor** — step-by-step: find the mangled vtable symbol and method symbol in libjvm, determine the slot index, add a `VtableSlot` entry to the appropriate `hotpatch/slots/*.h`, add it to `ALL_SLOTS[]` in `slot_descriptors.h`, run `make -C hotpatch test` to verify.
4. **Adding a new architecture** — checklist: implement `detail::platform_alloc_exec_page` / `platform_free_exec_page` / `platform_icache_flush` for the new arch, add a trampoline encoding block in `InlinePatch::apply`, add a CI job for the new runner, verify all tests pass.
5. **Running tests locally** — exact commands for each mode: standalone, standalone-asan, agent-mode, bench. Includes JDK version requirements and how to point `JAVA_HOME` at a specific JDK.
6. **Symbol cache** — explains the FNV-1a open-addressing cache, the `HP_SYM_NOT_FOUND` sentinel, and when to call `clear_symbol_cache`.
7. **Known limitations** — `InlinePatch` requires target functions to be at least 16 bytes long; `VtablePatch` affects all instances of the class globally; slot numbers are JVM-build-specific and may drift across minor JDK updates.

### 7c. `hotpatch/README.md` — agent author onboarding

A concise reference for someone writing a new experiment. Sections:

1. **What this is** — one paragraph: header-only library for patching HotSpot JVM internals at runtime; three patch types; works on macOS/aarch64 and Linux/x86_64+aarch64.
2. **Quick start** — a complete minimal agent in ~30 lines using `AgentContext`, showing `patch()`, `commit()`, and `on_death()`.
3. **Patch types** — a table:

   | Type | What it patches | Scope | Revertible |
   |---|---|---|---|
   | `VtablePatch` | C++ vtable slot | All instances of the class | Yes |
   | `InstanceVtablePatch` | C++ vtable slot | One object | Yes |
   | `InlinePatch` | Free function / non-virtual | Global | Yes |

4. **Finding slot numbers** — explains `VtableSlot` descriptors, `find_vtable_slot`, `expected_slot=-1` runtime discovery, and the `hotpatch/slots/` catalogue.
5. **Logging** — `hp::g_log_level`, `parse_log_level(options)`, `HP_ERR`/`HP_INFO`/`HP_DBG`.
6. **Platform notes** — the three supported targets, the Apple Silicon `vm_protect` requirement, the `InlinePatch` arch support matrix.
7. **Building** — `include ../../common.mk`, the `$(CXX) $(CXXFLAGS)` variables, `HP_ALLOW_RAW_SLOT` flag.

### 7d. Root `README.md` — framework section

Add a **Framework** section above the experiments table in the root `README.md`:

> ### Framework: `hotpatch/`
>
> All experiments share a header-only patching library at `hotpatch/hotpatch.h`. It provides symbol lookup, page-protection management, vtable patching, and inline trampolines — all portable across macOS/aarch64, Linux/x86_64, and Linux/aarch64.
>
> See [`hotpatch/README.md`](hotpatch/README.md) for agent author documentation and [`hotpatch/HACKING.md`](hotpatch/HACKING.md) for contributor notes.

---

## 6. What does NOT change

- `hotpatch.h` public API is fully backward-compatible. All existing experiments continue to compile and run unchanged.
- `slot_descriptors.h` and `hotpatch/slots/` are untouched.
- `hotpatch_bench.cpp` is untouched.
