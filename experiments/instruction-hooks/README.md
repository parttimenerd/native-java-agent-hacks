# instruction-hooks

Discover the HotSpot **template interpreter's** per-bytecode machine-code
codelets, patch a bytecode's dispatch entry, and attach a **hook to any JVM
bytecode instruction** that fires every time that bytecode executes.

## What it does

HotSpot's interpreter is a *template interpreter*: at startup it generates a
machine-code **codelet** for every bytecode and stores their entry points in a
`DispatchTable` indexed `[tos_state][bytecode]`. The interpreter's inner loop
dispatches each bytecode by jumping through this table.

This agent reaches into that table to provide three capabilities:

1. **Discover** — read `TemplateInterpreter::_normal_table` and list every
   bytecode → codelet address, using `Bytecodes::_name` for the mnemonic.
2. **Patch** — overwrite a dispatch-table entry so a bytecode runs different
   generated code. The tables live in writable `.bss`, so this is a plain
   pointer write — no `mprotect` needed. The wrapper codelets themselves are
   written to pages that are W^X (writable while generated, then flipped to
   read+execute before they are published).
3. **Hook** — generate a **wrapper codelet** (save all registers → call a C hook
   → restore → tail-jump to the original codelet) and point the dispatch entry
   at it. The hook then fires on every interpreted execution of that bytecode,
   and the JVM keeps running normally.

```
_active_table[tos][bytecode] ──▶  wrapper codelet
                                    save flags + all GP regs + xmm0
                                    call ih_dispatch(bytecode, tos)   ── your hook
                                    restore
                                    jmp  original_codelet             ── real bytecode runs
```

We patch `_normal_table` (persistence) and `_active_table` (immediate effect)
but deliberately **not** `_safept_table`, so we never interfere with the
interpreter's safepoint path. All patches revert on `VMDeath` and on
`Agent_OnUnload` (one once-guarded cleanup path). Unhooking restores both tables
to the original entry read from the normal table. The wrapper pages are
**intentionally leaked** after publish: another thread may still be executing
inside a wrapper when the entry is reverted, so unmapping it would be unsafe.

Symbols (`_normal_table`, `_active_table`, `Bytecodes::_name`, ...) are resolved
with `hp::find_local_symbol`. On Linux this reads libjvm's **on-disk `.symtab`**,
so it fails on a stripped libjvm; the agent then logs an error at VMInit and
stays inert (no panel, `hook()` returns `false`). Check with
`readelf -S libjvm.so | grep symtab`. Table sizes are validated from the symbol
sizes, and the bytecode count is read at runtime (`ih::num_codes()`, 239 on
JDK 25) rather than assumed.

## HTTP control panel

Loading the agent starts a small HTTP server on `127.0.0.1:<port>` (default
`7655`, set with `=port=NNNN`; an invalid or empty port makes agent load fail
with `JNI_ERR`; options combine with commas, e.g. `=quiet,port=8000`). It:

- **lists every bytecode instruction** with its codelet address, live fire
  count, and hook state (`GET /`, HTML, auto-refreshing; `GET /instructions`,
  JSON), and
- lets you **add / remove a print hook** on any instruction
  (`POST /hook?op=<name>&token=<t>`, `POST /unhook?op=<name>&token=<t>`).

State-changing requests are `POST` only and must carry the per-process random
token embedded in the served page (`GET /`); the `Host` header of every request
must be `127.0.0.1:<port>` or `localhost:<port>` (blocks DNS rebinding). A wrong
token or `Host` gets `403`, `GET /hook` gets `405`, an unknown `op` gets `404`,
a missing `op` or malformed request line gets `400`.

A *print hook* fires on every interpreted execution of that bytecode and emits a
**rate-limited** line (≤ ~5/sec per bytecode) via `write(2)` — printing
unthrottled with `fprintf` from the interpreter's hottest path would flood and
deadlock.

```sh
make serve        # opens http://127.0.0.1:7655/ + runs an interpreted workload
# then, in a browser or with curl:
curl "http://127.0.0.1:7655/instructions"      # JSON list of all instructions
TOKEN=$(curl -s http://127.0.0.1:7655/ | grep -o 'token=[0-9a-f]*' | head -1 | cut -d= -f2)
curl -X POST "http://127.0.0.1:7655/hook?op=iadd&token=$TOKEN"    # add a print hook to iadd
curl -X POST "http://127.0.0.1:7655/unhook?op=iadd&token=$TOKEN"  # remove it
```

The server binds to loopback only. Verified live: adding `iadd` produces
`[instr-hook] iadd executed (count=..., tos=4)` lines; removing it restores the
original dispatch entry and the prints stop.

## Java API

```java
InstructionHooks.discover();            // print the bytecode -> codelet map
InstructionHooks.hook("iadd");          // attach the counting hook to a bytecode
InstructionHooks.count("iadd");         // times it fired while hooked (-1: unknown opcode)
InstructionHooks.unhookAll();           // revert every hook
InstructionHooks.port();                // HTTP panel port
```

The hook is replaceable from native code through the extension point
`ih::set_hook(hook_fn)` (`using hook_fn = void(*)(int bc, int state)`);
`nullptr` restores the default, which increments a per-bytecode atomic counter
and emits a rate-limited print. Any hook must be **leaf / async-signal-safe** —
no JNI, no allocation, no locks — because it runs on the interpreter's hottest
path.

## Build & run

```sh
make            # builds build/libinstruction_hooks.{so,dylib} + build/InstructionHooks.class
make test       # discovery + hook 'iadd' under -Xint, checks it fires
make check      # prints PASS: instruction-hooks (the test accepts PASS or SKIP)

# Manually, attach to any bytecode:
java -Xint -agentpath:$PWD/build/libinstruction_hooks.so -cp build InstructionHooks invokevirtual
```

Example (verified) output:

```
[  96] iadd                 codelet=0x...fdc0
[132] iinc                 codelet=0x...07ca
[182] invokevirtual        codelet=0x...748a
...
    hook installed: true
    busyLoop(200000) = 20000100000     # correct result — interpreter state preserved
    fired during run:  220948
[3] PASS — hook fired on 'iadd'
```

## Limitations

- **Interpreter-only.** JIT-compiled or inlined code bypasses the interpreter
  dispatch entirely, so a hook only fires while the bytecode is interpreted. Use
  `-Xint` for full coverage (the demo/test do). This is the same fundamental
  ceiling as `Method*` entry-point patching.
- **Global, not per-method.** A hook fires for that bytecode *everywhere*. For
  per-method filtering you'd add a check on the interpreter's current `Method*`
  register inside the hook (extra hot-path cost).
- **HotSpot rewrites some bytecodes.** The interpreter replaces e.g. `getfield`,
  `invokevirtual`, `aload_0`+`getfield` with `fast_*` variants at link/resolve
  time, so hooking the original opcode may stop firing once a site is rewritten;
  hook the `fast_*` entry too if you need those sites.
- **Stripped libjvm is unsupported** (see above): no `.symtab`, no symbols, an
  inert agent.
- **Hot path discipline.** The hook runs on every execution of the bytecode
  across all threads — keep it tiny and async-signal-safe.
- **Hook codegen verified on x86_64 and aarch64.** Discovery and dispatch-patch
  work on any arch. The register-preserving wrapper codelets are implemented and
  verified on both x86_64 (Linux) and aarch64 (macOS Apple Silicon). On other
  architectures `hook()` returns `false` rather than run unverified code.
- **Version-specific.** The dispatch-table symbols (`TemplateInterpreter::
  _normal_table` / `_active_table`), `Bytecodes::_name`, and the table geometry
  are HotSpot-internal; sizes are validated against the symbol sizes at load.

## Verified on

OpenJDK 25 (Temurin 25.0.1) · Linux x86_64 — Discovery + hook fire + correct
arithmetic across the hook + clean revert on `VMDeath`, all confirmed.

SapMachine 26 · macOS aarch64 (Apple Silicon) — same confirmations; aarch64
wrapper codelet (`stp/ldp x0–x17`, `stp/ldp q0–q7`, MOVZ for bc/state,
LDR-literal + BLR for dispatch, LDR-literal + BR for original) verified.
Wrapper page uses `MAP_JIT` + `pthread_jit_write_protect_np` (required by
macOS PPL for JIT pages).
