# vtable-instance-patch

Standalone C++ demo of per-object vtable patching — the technique behind
`hp::InstanceVtablePatch` in this repository.

## What it demonstrates

Instead of patching the shared class vtable (which affects all instances), this
technique allocates a private copy of the vtable for a single object and redirects
only that object's `vptr` to the copy. Other instances continue to use the original
shared table.

```
Shared Dog vtable           fido's private vtable copy
slot 0: &Dog::speak ─────► (unchanged) Dog::speak
                      ↗
                   fido's vptr now points here
                      │
                      └── slot 0 patched to &hook_speak ◄──── only fido is hooked

rex's vptr still points at the shared vtable → rex.speak() is unaffected
```

## Build & run

```sh
make check    # compiles and prints PASS: vtable-instance-patch
```

## Verified on

macOS aarch64 (Sequoia), Linux x86_64 (Ubuntu 22.04)
