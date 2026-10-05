# tty-hijack + heap-dumper-sanitizer improvements

**Date:** 2026-10-05  
**Scope:** tty-hijack compile fix + clean consolidation; heap-dumper-sanitizer correctness, options, and `Agent_OnAttach`

---

## 1. tty-hijack refactor

### Problem

`tty_compressor.cpp` has its own inline copies of helpers (`Diagnostics`, `Stats`, `LogBuffer`, `safe_localtime`, `current_pid`, `has_gz_extension`, `make_log_path`) that were already centralized into `agents/common/agent_common.h` (used by `tty_ws.cpp` and `tty_jfr.cpp`). It also:

- Omits `#include "hotpatch/hotpatch_jni.h"` — `hp::setup_events` is not found
- Uses `std::span` and `string_view::starts_with` (C++20) while the project builds with `-std=c++17`

Result: **does not compile**.

### Changes

**`tty-hijack/Makefile`**

After the `include ../common.mk` line, override the standard flag:

```make
CXXFLAGS := $(CXXFLAGS:-std=c++17=-std=c++20)
```

The override applies only to this subproject; `common.mk` stays at C++17 for the rest of the fleet.

**`agents/compressor/tty_compressor.cpp`**

1. Replace the inline `Diagnostics`, `Stats`, `LogBuffer`, platform helpers, and path helpers with `#include "agents/common/agent_common.h"` (already used by ws and jfr).
2. Add `#include "hotpatch/hotpatch_jni.h"` for `hp::setup_events`.
3. Remove the local `Config` struct helpers; keep only the five agent-specific fields (`path`, `path_is_file`, `verbose`, `skip_original_write`, `soft_install`).
4. Rewrite `parse_options` using the same comma-separated token pattern as `tty_ws.cpp`: iterate tokens, `option.starts_with("prefix=")` per keyed option, exact `option == "flag"` for boolean flags.
5. Replace all calls to the removed local helpers with their `tty_agents::` equivalents from `agent_common.h`.

**`tty_ws.cpp` and `tty_jfr.cpp`**

Cosmetic consistency pass only — make option-parsing style match the refactored compressor exactly. No functional changes.

**`agent_common.h`**

No changes needed — already correct C++20.

### Verification

Existing targets cover everything:

```sh
make -C tty-hijack all          # must compile cleanly
make -C tty-hijack check-all    # 24 checks across all three agents
```

---

## 2. heap-dumper-sanitizer improvements

### Part A: Correctness and portability

**Remove "G1 GC only" disclaimer**  
The agent patches `DumpWriter::flush`, a shared-vtable slot that is collector-independent. The existing parallel-dump test (`PARALLEL-DEMO-PASS`) already exercises multi-worker paths. The README caveat is wrong and should be removed.

**Reliable path capture**  
Currently `capture_dump_path()` scans DumpWriter memory *after* the dump starts — a heuristic with `safe_probe` fallbacks that can miss. Replace with entry-point capture:

- `replacement_execute`: the `HeapDumpDCmd` object already holds the user's requested path as a dcmd argument string. Read it from the structured dcmd args *before* calling `g_orig_execute`. No heap scanning needed.
- `replacement_dumpheap0`: already receives `jstring outputfile`. Convert to C string via JNI at entry and store immediately.

Store in the existing `g_dump_path[4096]`. Remove `capture_dump_path()` and `g_path_attempted`.

**`Agent_OnAttach`**  
Add `Agent_OnAttach(JavaVM*, char*, void*)`:

- Same option parsing as `Agent_OnLoad`
- Same vtable patch installation via `g_ctx`
- Skip `VMInit` (already fired); install `VMDeath` + `ClassPrepare` callbacks directly
- Install the MXBean patch immediately (class may already be loaded) via `try_install_mx_dumpheap_patch()`
- Return `JNI_ERR` with rollback on any failure (same pattern as `Agent_OnLoad`)

### Part B: Options system

Replace `hp::parse_log_level(options)` as the sole parser with a proper comma-separated parser matching the tty-hijack style.

**Option table:**

| Option | Default | Meaning |
|---|---|---|
| `verbose` | off | Log level → info+debug (same as before) |
| `quiet` | off | Log level → errors only |
| `trace` | off | Log level → trace |
| `skip_marker` | off | Skip injecting the `0xDE` redaction marker into plain dumps |
| `no_verify_sweep` | off | Skip the post-dump file verification sweep |

Rules:
- Unknown or malformed options → `JNI_ERR` at startup (fail-loud, same as tty agents)
- Log-level keywords are mutually exclusive; last one wins (matches `parse_log_level` existing behavior)
- `skip_marker` and `no_verify_sweep` are independent boolean flags

Implementation: add a `SanitizerConfig` struct with `bool skip_marker`, `bool no_verify_sweep`; parse once in `Agent_OnLoad` / `Agent_OnAttach`; gate the marker splice and verification sweep on their flags.

### Part C: README + Demo updates

**README:**
- Remove G1 caveat from "Constraints and limitations"
- Add options table (matching the one above)
- Add `Agent_OnAttach` usage example:
  ```sh
  jcmd <pid> JVMTI.agent_load /abs/path/libheap_dumper_sanitizer.dylib verbose
  jcmd <pid> JVMTI.agent_load /abs/path/libheap_dumper_sanitizer.dylib skip_marker,quiet
  ```
- Remove the "path not discovered — marker splice skipped" footnote (path capture is now reliable)

**`Demo.java`:**  
No new test scenarios required. The 8 existing scenarios (DEMO-PASS through PARALLEL-DEMO-PASS) remain the gate. `skip_marker` / `no_verify_sweep` can be verified manually but are not gated.

---

## Execution order

1. Fix tty-hijack (compile fix + clean consolidation) — bounded, mechanical
2. Improve heap-dumper-sanitizer — new features on a working base
3. Single commit round covering both

---

## Out of scope

- `path=` / `logdir=` redirect for the sanitizer (heap dumps already land in the right place)
- `INSTANCE_DUMP` scalar field zeroing (use `hprof-redact --complete` for that)
- Windows support for either agent
- New tty-hijack test scenarios beyond `check-all`
