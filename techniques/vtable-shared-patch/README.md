# vtable-shared-patch

Standalone C++ demo of shared vtable patching — the technique behind
`hp::VtablePatch` in this repository.

## What it demonstrates

Every C++ object whose class has virtual functions stores a hidden `vptr` pointing
at the class's shared vtable (a table of function pointers). Overwriting a slot in
that shared table redirects every live instance through the new function instantly,
without touching any object.

```
Before patch:
  Dog vtable (shared by fido and rex)
  slot 0: &Dog::speak ──► "Woof!"

After patch:
  slot 0: &hook_speak ──► "[HOOK] intercepted … → Woof!"

After revert:
  slot 0: &Dog::speak ──► "Woof!"
```

Both `fido` and `rex` are affected by the patch, then restored.

## Platform notes

**Linux:** vtables live in `.data.rel.ro` (a private, read-only file mapping).
Making the page writable requires `mprotect(PROT_READ|PROT_WRITE|PROT_EXEC)` to
trigger a copy-on-write page promotion.

**macOS:** the kernel's Page Protection Layer (PPL) rejects `mprotect(PROT_WRITE)`
on compiled vtable pages. This demo clones the vtable into a heap-allocated
`MAP_ANONYMOUS` page instead — the same approach used for private per-object
copies in production agents.

## Build & run

```sh
make check    # compiles and prints PASS: vtable-shared-patch
```

## Verified on

macOS aarch64 (Sequoia), Linux x86_64 (Ubuntu 22.04)
