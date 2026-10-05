# tty-capture UL stdout/stderr hooks — Design

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add `LogStdoutOutput` and `LogStderrOutput` vtable hooks to `tty_compressor` and `tty_ws` so that `-Xlog:gc` (and any other UL output routed to stdout/stderr) is captured in the gz file / WebSocket stream without requiring `::tty` routing.

**Architecture:** Each agent gets two new `hp::VtablePatch<XlogWriteFn>` globals plus a thin hook function that appends the UL message string to the same sink as the existing tty hook. The UL hook reuses the existing `g_log` / broadcast infrastructure; no new buffers or threads. Class-level vtable patches (not instance), so they fire for every `LogStdoutOutput`/`LogStderrOutput` instance (there is only one of each).

**Tech Stack:** C++20, hotpatch `VtablePatch<>`, `HP_SLOT_INHERITED_ARGS`, existing `agent_common.h` `LogBuffer` / ws broadcast.

---

## Files

- Modify: `tty-capture/agents/compressor/tty_compressor.cpp`
- Modify: `tty-capture/agents/ws/tty_ws.cpp`
- Modify: `tty-capture/README.md`
- Modify: `tests/agents/test_tty_capture.py`

---

## New globals (both agents)

```cpp
using XlogWriteFn = void (*)(void*, const void*, const char*);
static XlogWriteFn g_orig_xlog_stdout = nullptr;
static XlogWriteFn g_orig_xlog_stderr = nullptr;
static hp::VtablePatch<XlogWriteFn> g_patch_stdout;
static hp::VtablePatch<XlogWriteFn> g_patch_stderr;
```

## Hook function (compressor)

```cpp
static void hooked_xlog_write(void* self, const void* dec, const char* msg,
                               XlogWriteFn orig) noexcept {
    if (orig) orig(self, dec, msg);
    if (!msg) return;
    const size_t n = strlen(msg);
    g_stats.writes.fetch_add(1, std::memory_order_relaxed);
    g_stats.bytes.fetch_add(n, std::memory_order_relaxed);
    g_log.append({msg, n});
}
static void hooked_xlog_stdout(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stdout);
}
static void hooked_xlog_stderr(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stderr);
}
```

For tty_ws, replace `g_log.append({msg, n})` with the ws broadcast call.

`skip_original_write` applies: when set, `orig` is not called (same as tty hook behaviour).

## install() additions

After the existing tty patch block:

```cpp
if (g_patch_stdout._init(
        HP_SLOT_INHERITED_ARGS(LogStdoutOutput, LogFileStreamOutput, write, LogDecorations),
        hooked_xlog_stdout))
    g_orig_xlog_stdout = g_patch_stdout.orig;
else
    INFO(g_config.verbose, "LogStdoutOutput hook failed (UL stdout not captured)");

if (g_patch_stderr._init(
        HP_SLOT_INHERITED_ARGS(LogStderrOutput, LogFileStreamOutput, write, LogDecorations),
        hooked_xlog_stderr))
    g_orig_xlog_stderr = g_patch_stderr.orig;
else
    INFO(g_config.verbose, "LogStderrOutput hook failed (UL stderr not captured)");
```

UL hook failures are non-fatal: the agent continues with tty-only capture. `soft_install` is not required for this path — UL hooks failing does not prevent the gz from being written.

## uninstall() additions

```cpp
g_patch_stdout.revert();
g_patch_stderr.revert();
g_orig_xlog_stdout = g_orig_xlog_stderr = nullptr;
```

---

## README changes

- Capture table: `✓` for `-Xlog:gc` and `-Xlog:gc::stderr` rows for `compressor` and `ws` variants (previously `✗`).
- "What is captured" note: demote `::tty` routing from requirement to tip — now only needed for older JDK versions where the UL vtable hook may not exist.
- Options tables: no changes needed (no new options).

---

## Testing

Add two new tests to `tests/agents/test_tty_capture.py`:

1. `test_tty_compressor_captures_ul_gc_output` — run with `-Xlog:gc*` (no `::tty`), decompress gz, assert `b"[gc"` in content.
2. `test_tty_ws_captures_ul_gc_output` — run ws agent with `-Xlog:gc*`, connect WebSocket client, assert a line containing `[gc` is received within timeout.

These complement the existing `test_tty_hijack_gz_contains_real_tty_output` test (which uses `-XX:+PrintCompilation` for the tty path).

---

## Constraints

- UL writes arrive as a fully-formatted, newline-terminated string in `msg`. No decoration parsing is needed for the gz/ws use case (unlike tty_jfr which extracts level/area for JFR fields).
- The `VtablePatch` is class-level, so it patches all instances simultaneously and requires no `find_symbol("_tty")` equivalent — the slot lookup against the class vtable is sufficient.
- `hooked_xlog_write` must not call `g_log.append` when `g_config.skip_original_write` is true and the caller is on the JVM main thread — wait, no: `skip_original_write` only suppresses forwarding to `orig`, it does NOT suppress capture. Capture always happens. This matches the tty hook behaviour.
