# techniques/

Standalone C++ demos — no JVM, no JVMTI — that illustrate the core interception
techniques used by the agents in this repository.

Each subdirectory builds a single `demo` binary and exits 0 on success.

| Directory | Technique | JVM analogue |
|---|---|---|
| [`vtable-shared-patch`](vtable-shared-patch/) | Patch a slot in the shared vtable so all instances see the new behaviour | `hp::VtablePatch` |
| [`vtable-instance-patch`](vtable-instance-patch/) | Clone the vtable for one object so only that instance is affected | `hp::InstanceVtablePatch` |
| [`inline-trampoline`](inline-trampoline/) | Overwrite a function's first bytes with a `movabs/jmp` trampoline | `hp::InlinePatch` |
| [`method-ptr-surgery`](method-ptr-surgery/) | Atomically swap an entry-function pointer in a struct | `Method*` `_from_interpreted_entry` / `_i2i_entry` surgery |

## Build & run all

```sh
make check   # from repo root — builds and runs every demo, prints PASS: <name>
```

Or per-demo:

```sh
cd vtable-shared-patch && make check
```

## Platform support

All demos work on Linux x86_64 and macOS aarch64 (and x86_64).

macOS notes:
- `vtable-shared-patch` and `vtable-instance-patch` use a heap-allocated vtable
  copy to avoid PPL restrictions on compiled segment pages.
- `inline-trampoline` falls back to a function-pointer swap on aarch64 because
  Apple Silicon's PPL blocks in-place patching of code pages.

Linux notes:
- `vtable-shared-patch` requires `mprotect(PROT_READ|PROT_WRITE|PROT_EXEC)` to
  promote the read-only `.data.rel.ro` page to a writable anonymous COW copy.
