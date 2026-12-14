# vtable-instance-patch

Standalone C++ demo of per-object vtable patching — the technique behind
`hp::InstanceVtablePatch` in this repository.

## What it demonstrates

Instead of patching the shared class vtable (which affects all instances), this
technique allocates a private copy of the vtable for a single object and redirects
only that object's `vptr` to the copy. Other instances continue to use the original
shared table.

```
rex  ── vptr ──► shared Dog vtable     [speak → Dog::speak]
fido ── vptr ──► fido's private copy   [speak → hook_speak ─► Dog::speak]
```

The copy includes the two Itanium-ABI words that precede slot 0
(offset-to-top and the RTTI pointer), so `typeid` / `dynamic_cast` still work on
the patched object — the demo checks `typeid(fido) == typeid(Dog)` while
patched. Reverting stores the shared vtable back into fido's vptr and frees
the copy. No page protections change: the shared vtable is only read.

## Build & run

```sh
make run      # builds build/demo and runs it
make check    # prints PASS: vtable-instance-patch
```

## Verified on

macOS aarch64 (Sequoia), Linux x86_64 (Ubuntu 22.04)
