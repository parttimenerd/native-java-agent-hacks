# jit-suppressor

JVMTI agent that prevents named classes or methods from being JIT-compiled by
calling `Method::set_not_compilable()` directly on each method at runtime.

## Java API

```java
JitSuppressor.suppress("com/example/Foo");          // whole class
JitSuppressor.suppress("com/example/Foo", "compute"); // one method
JitSuppressor.allow("com/example/Foo");             // re-enable
JitSuppressor.isSuppressed("com/example/Foo");      // → true/false
```

## Building and testing

```sh
make -C jit-suppressor all
make -C jit-suppressor test
```

## Technique

**Why not `InstanceVtablePatch`?**  `CompileQueue` has no vtable — `add()` is a
non-virtual method in a concrete class.  Patching `__TEXT` is blocked on Apple
Silicon (PPL).

**What we do instead:**  `Method::set_not_compilable(reason, comp_level=-1, report=false)`
sets two flag bits (0x100 and 0x200) in `Method._flags` at offset `+0x30`, which
makes `CompileBroker::compilation_is_prohibited()` return `true` for every compile
attempt — identical to `-XX:CompileCommand=exclude`, applied at runtime without a
restart.

The JVMTI `GetClassMethods` API returns `jmethodID` values; on HotSpot,
`jmethodID` is `Method**`, so `Method* = *((Method**)jmethodID)`.

`allow()` atomically clears the two flag bits with a CAS loop.

**Future-loaded classes:** `ClassPrepare` events fire before methods are first
called.  If the class name is already in the suppression set, all its methods are
marked immediately.

## Useful angle

Runtime equivalent of `-XX:CompileCommand=exclude`, no JVM restart needed.
Useful for isolating an interpreter regression, pinning a suspect class to
interpreted mode for debugging, or measuring the JIT contribution of a single class.

## Fun angle

Freeze one class in interpreted mode while everything else JITs around it.

## Revert / cleanup

`allow()` clears the flags atomically.  No vtable patches to revert.

## Notes

- `set_not_compilable` symbol: `__ZN6Method18set_not_compilableEPKcib`
- Flag offsets verified by disassembly on SapMachine 25 aarch64 macOS Sequoia.
- `jmethodID` indirect-pointer layout verified via `Method::checked_resolve_jmethod_id`.
- `allow()` direct bit-clear is safe only on this specific JVM version; verify
  `NOT_COMPILABLE_BITS` (0x300) on version change by re-disassembling
  `is_not_compilable(-1)`.

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
