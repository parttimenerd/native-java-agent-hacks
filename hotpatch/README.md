# hotpatch.h

Header-only C++ library for hot-patching HotSpot JVM internals on macOS/aarch64.

## Primitives

### Symbol scanning

```cpp
void* ptr = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
```

Scans all loaded Mach-O images for a symbol by name. Returns the runtime address.

### Page protection

```cpp
hp::make_writable(vtable_slot_ptr, sizeof(void*));
// patch ...
hp::restore_protection(vtable_slot_ptr, sizeof(void*), VM_PROT_READ | VM_PROT_EXECUTE);
```

Uses Mach `vm_protect` (not POSIX `mprotect`) to make `__DATA_CONST` vtable pages
writable on Apple Silicon. Does not work on `__TEXT` pages (PPL blocks that).

### In-place vtable patch (`VtablePatch`)

Patches one slot of a shared C++ vtable. Affects **all instances** of the class.

```cpp
hp::VtablePatch patch;
patch.apply("libjvm", "__ZTV25VM_G1CollectForAllocation", 0, my_doit_fn);
// all VM_G1CollectForAllocation instances now call my_doit_fn
patch.revert();
```

### Per-instance vtable swap (`InstanceVtablePatch`)

Creates a private copy of one object's vtable, patches slots in the copy, and
swaps the object's vptr to point to the copy. No `mprotect` needed.

```cpp
hp::InstanceVtablePatch patch;
patch.apply(java_thread_ptr, 10, my_is_hidden_fn, 35);
// only this JavaThread is affected; all others are unchanged
patch.revert();
```

Multi-slot variant:
```cpp
hp::InstanceVtablePatch patch;
patch.prepare(obj, 35);
patch.patch_slot(10, fn_a);
patch.patch_slot(22, fn_b);
patch.commit(obj);
// ...
patch.revert();
```

## Usage

Copy `hotpatch.h` into your project. All functions are `inline` (no separate
compilation unit needed).

```cpp
#include "hotpatch.h"
```

## Test

```sh
make test
```

Runs a self-contained smoke test with a synthetic C++ class (no JVM required).

## Platform

Verified on: SapMachine 25 aarch64 macOS Sequoia.
Vtable slot numbers are specific to this JVM version — verify with `nm` before use.
See [HOT.md](../HOT.md) for the full analysis.
