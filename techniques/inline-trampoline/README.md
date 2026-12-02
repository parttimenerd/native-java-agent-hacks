# inline-trampoline

Standalone C++ demo of in-place function patching — the technique behind
`hp::InlinePatch` in this repository.

## What it demonstrates

Overwrites the first 12 bytes of a target function with a `movabs rax, <addr>`
(10 bytes) + `jmp rax` (2 bytes) trampoline. All callers are redirected to the
hook without any vtable or function pointer changes.

The displaced original bytes are saved to a bounce stub that appends its own
`jmp` back to `fn+12`, allowing the hook to call the original logic.

```
Original add():                  After patch:
48 B8 <hook_addr>  ──────────►  hook_add() intercepts and counts
FF E0 (jmp rax)                     │
...rest of add...                   └── calls bounce stub
                                         displaced bytes + jmp to fn+12
```

**On aarch64 / macOS:** Apple Silicon's PPL blocks in-place patching of code
pages. The demo falls back to a function-pointer swap — identical observable
behaviour, different mechanism.

## Build & run

```sh
make check    # compiles and prints PASS: inline-trampoline
```

## Verified on

macOS aarch64 (Sequoia) — function-pointer swap path  
macOS x86_64, Linux x86_64 (Ubuntu 22.04) — true in-place trampoline
