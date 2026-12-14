# inline-trampoline

Standalone C++ demo of in-place function patching — the technique behind
`hp::InlinePatch` in this repository. No JVM involved.

## What it demonstrates

Overwrites the first bytes of a non-virtual function `add()` with an absolute
jump to `hook_add()`. Every caller is redirected without touching any call site,
vtable or function pointer. The displaced original instructions are copied into
a *bounce stub* that ends with a jump back to `add()+N`, so the hook can still
call the original logic. Reverting writes the saved bytes back.

```
before:  caller ──► add():  [prologue][body … ret]

after:   caller ──► add():  [JUMP hook_add][body … ret]
                                  │              ▲
                                  ▼              │ jump back past the patch
                    hook_add() ──► bounce stub: [displaced prologue][JUMP add+N]
```

| | Jump written over `add()` | Bounce stub |
|---|---|---|
| x86_64 | `movabs rax, hook; jmp rax` (12 bytes) | `endbr64` + displaced bytes + `jmp rel32` |
| aarch64 | `ldr x9, #8; br x9; .quad hook` (16 bytes) | displaced bytes + `ldr/br` jump |

## Platform notes

- **Linux:** the code page is made writable with `mprotect(PROT_READ|PROT_WRITE|PROT_EXEC)`
  — Ubuntu 26+ kernels refuse to drop `PROT_EXEC` from an executing page, so
  plain `PROT_READ|PROT_WRITE` fails.
- **Linux x86_64, CET/IBT:** the jump back into the middle of `add()` must be a
  *direct* `jmp rel32` (indirect jumps need an `endbr64` landing pad), so the
  bounce page is allocated within ±2 GB of `add()`.
- **macOS:** `__TEXT` pages have max-protection R-X, so the first patch uses a
  COW remap (copy page → patch copy → `vm_remap` over the original), the same
  approach as `hotpatch.h`'s `patch_text_bytes_macos()`.

## Build & run

```sh
make run      # builds build/demo and runs it
make check    # prints PASS: inline-trampoline
```

## Verified on

macOS aarch64 (Sequoia), macOS x86_64 (via Rosetta 2), Linux x86_64 (Ubuntu)
