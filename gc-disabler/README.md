# gc-disabler

Suppresses all G1GC pauses permanently for the lifetime of the JVM. A simpler,
always-on reference implementation — see `gc-toggle/` for the version with a
runtime Java API to enable/disable suppression on demand.

## What it does

Every G1 GC cycle is dropped at the vtable level — the JVM never evacuates
objects, runs concurrent marking, or compacts the heap. Allocation continues
until regions are exhausted; at that point `VM_G1CollectForAllocation::doit()`
returns null, which surfaces as `OutOfMemoryError` on the Java side.

## Technique: vtable surgery on two C++ hierarchies

Two separate patch types are used because the target objects live in different
memory regions:

### 1. G1CollectedHeap (per-instance copy-on-write)

`G1CollectedHeap` is a heap-allocated singleton. Its vtable lives in
`__DATA_CONST` and is shared with every other `CollectedHeap` subclass.
Patching it in-place would affect hypothetical other heap types.

Instead, `hp::InstanceVtablePatch` (from `hotpatch.h`) makes a private
`malloc`'d copy of the vtable, patches two slots:

| Slot | Method | Replacement |
|---|---|---|
| 23 | `collect(GCCause)` | no-op — suppresses `System.gc()` |
| 24 | `do_full_collection(bool)` | no-op — suppresses explicit full GCs |

…then atomically swaps the object's vptr to the copy. All other
`CollectedHeap`-derived objects are unaffected.

### 2. VM_G1CollectForAllocation / VM_G1CollectFull (in-place via vm_protect)

These `VM_Operation` subclasses are stack-allocated at every GC trigger
point; they are never shared with other vtable users. `hp::VtablePatch`
patches slot 0 (`doit()`) in-place using Mach `vm_protect` to temporarily
make `__DATA_CONST` writable.

The replacement `doit()` for `VM_G1CollectForAllocation` reads `_word_size`
at offset `+0x20` in the operation struct, calls
`G1CollectedHeap::attempt_allocation_at_safepoint(word_size, false)` directly
(bypassing GC), and stores the result at `+0x28` (`_result`). If the heap has
no free region, `attempt_allocation_at_safepoint` returns `nullptr` → OOM.

```
VM_G1CollectForAllocation::doit()  ← in-place vtable patch (slot 0)
  skip GC
  call attempt_allocation_at_safepoint(word_size, false)
  write result → _result field
  return  (caller picks up result or OOM)
```

### Symbol resolution

All private JVM symbols are located at runtime via `hp::find_symbol` which
walks Mach-O `LC_SYMTAB` entries in the loaded `libjvm.dylib` image — the
same approach used by async-profiler.

## Build

```sh
make        # builds libgc_disabler.dylib
```

Requires: a JDK on `PATH` (for `JAVA_HOME` detection).

## Run

```sh
java -Xmx14g -Xms1g \
     -Xlog:gc*:stdout:time \
     -agentpath:$PWD/libgc_disabler.dylib \
     -cp . AllocTest
```

With GC suppressed you should see **zero GC log lines** while allocation
proceeds. When heap regions are exhausted the process gets an OOM.

## Test

```sh
make test
```

Runs `AllocTest` with `-Xlog:gc*`, expecting no GC pause lines. Expected output
ends with an OOM line and zero `[gc]` log entries.

## Notes

- This agent suppresses GC **permanently** from VMInit onwards because it has
  no Java API — the vtable patches are never reverted. The underlying
  `hp::InstanceVtablePatch` / `hp::VtablePatch` objects do hold the original
  function pointers and could revert them; `gc-toggle/` exposes exactly that
  as `GcToggle.enable()` / `GcToggle.disable()`.
  Use `gc-toggle/` for runtime control.
- `G1CollectedHeap` vtable slots 23/24 are version-specific — verify with
  `lldb` if the JVM version changes.
- Tested on SapMachine 25 · aarch64 · macOS Sequoia.
