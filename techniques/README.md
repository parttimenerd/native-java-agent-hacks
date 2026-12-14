# techniques/

Small, self-contained demos of the core interception techniques used by the
agents in this repository. Each one isolates a single technique so it can be
read in one sitting before tackling the real agents.

## Standalone C++ demos (no JVM)

Each builds a single `build/demo` binary that prints what it does and exits 0
(printing `PASS: <name>`) only if every check passed.

| Directory | Technique | JVM analogue |
|---|---|---|
| [`vtable-shared-patch`](vtable-shared-patch/) | Patch a slot in the shared vtable so all instances (even new ones) see the new behaviour | `hp::VtablePatch` |
| [`vtable-instance-patch`](vtable-instance-patch/) | Clone the vtable for one object so only that instance is affected | `hp::InstanceVtablePatch` |
| [`inline-trampoline`](inline-trampoline/) | Overwrite a function's first bytes with a jump to a hook, with a bounce stub to call the original | `hp::InlinePatch` |
| [`method-ptr-surgery`](method-ptr-surgery/) | Atomically swap an entry-function pointer in a struct | `Method*` `_from_interpreted_entry` / `_i2i_entry` surgery |
| [`find-symbol`](find-symbol/) | Find a symbol by scanning a loaded library's symbol table | `hp::find_symbol` |

## JVMTI agent demos

Minimal agents (built with `../../common.mk`, run against `Demo.java`):

| Directory | Technique |
|---|---|
| [`jni-field-read`](jni-field-read/) | Read `Thread.eetop` (the native `JavaThread*`) and write `Thread.name` via JNI field accessors |
| [`template-interpreter-patch`](template-interpreter-patch/) | Redirect one bytecode's entry in `TemplateInterpreter::_normal_table` / `_active_table` through a counting wrapper codelet (needs `-Xint`) |

## Build & run

Every directory has the same targets:

```sh
cd vtable-shared-patch
make          # build into build/
make test     # run with full output (non-zero exit on failure)
make check    # quiet: prints PASS: <name> or the output plus FAIL: <name>
make clean
```

`pytest tests/agents/test_techniques_*.py` asserts on the output of all of them.

## Platform support

All demos work on Linux x86_64 and macOS aarch64; the standalone demos also
build for macOS x86_64.

macOS notes:
- `vtable-shared-patch` makes the `__DATA_CONST` vtable page writable with Mach
  `vm_protect()` (POSIX `mprotect` is refused there).
- `vtable-instance-patch` never writes the shared vtable — its copy is ordinary
  heap memory.
- `inline-trampoline` patches `__TEXT` with a COW remap (`vm_remap` of a patched
  copy over the original page), because `__TEXT` has max-protection R-X.

Linux notes:
- `vtable-shared-patch` uses `mprotect(PROT_READ|PROT_WRITE|PROT_EXEC)` to
  promote the read-only `.data.rel.ro` page to a writable anonymous COW copy.
- `inline-trampoline` writes code with `mprotect(RWX)` (newer kernels refuse to
  drop `PROT_EXEC` from an executing page) and keeps its bounce stub within
  ±2 GB so the CET/IBT-safe `jmp rel32` back into the function reaches.
