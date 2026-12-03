# vtable-shared-patch

Standalone C++ demo of shared vtable patching — the technique behind
`hp::VtablePatch` in this repository.

## What it demonstrates

Every C++ object whose class has virtual functions stores a hidden `vptr` pointing
at the class's shared vtable (a table of function pointers). Writing one slot in
that table redirects every live instance through the new function pointer, without
touching any object.

```
Before patch:
  Dog vtable (one copy, shared by fido and rex)
  slot 0: &Dog::speak ──► "Woof!"

After write:
  slot 0: &hook_speak ──► "[HOOK] intercepted … → Woof!"

After revert:
  slot 0: &Dog::speak ──► "Woof!"
```

Both `fido` and `rex` are affected. Their `vptr` fields are never touched.

## Platform notes

**Linux:** vtables live in `.data.rel.ro` (a read-only file mapping).
`mprotect(PROT_WRITE)` triggers a copy-on-write page promotion so the write
goes to a private anonymous page at the same virtual address. Object vptrs
are never touched.

**macOS:** vtables land in `__DATA_CONST __const`. POSIX `mprotect(PROT_WRITE)`
is rejected by the Page Protection Layer (PPL / `EACCES`), but the Mach
`vm_protect()` call bypasses PPL for `__DATA_CONST` and succeeds — the same
approach used by `hp::VtablePatch` in the JVM agents. Object vptrs are never
touched.

## Build & run

```sh
make check    # compiles and prints PASS: vtable-shared-patch
```

## Verified on

macOS aarch64 (Sequoia), Linux x86_64 (Ubuntu 22.04)
