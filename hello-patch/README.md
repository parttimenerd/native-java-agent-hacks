# hello-patch

Minimal JVMTI agent that demonstrates `hp::InstanceVtablePatch` — patching one
object's vtable slot without touching the shared class vtable.

## What it does

Intercepts `G1CollectedHeap::name()` on the live heap singleton. After load, any
call to the native returns `"[patched] G1"` instead of `"G1"`. The patch is
visible to Java via `ManagementFactory.getGarbageCollectorMXBeans()` and to any
diagnostic code that calls `heap->name()` through the vtable.

A counter tracks how many times the intercepted `name()` was called; the agent
logs the count and the patched return value on VMDeath and reverts the patch.

## Technique

`hp::InstanceVtablePatch` — per-object vptr swap:

1. Allocate a private copy of the heap object's vtable.
2. Overwrite slot N (`G1CollectedHeap::name()`) in the copy with the hook.
3. Redirect `heap_obj->vptr` to the copy.
4. The original shared vtable is never touched; all other heap objects are unaffected.

A `thread_local` buffer in the replacement function makes `name()` safe to call
concurrently from diagnostic threads without heap allocation.

This agent also contains a standalone `vtable_demo` binary (`vtable_demo.cpp`)
that demonstrates the same technique without a JVM.

## Build

```sh
make        # builds libhello_patch.dylib + HelloPatch.class + vtable_demo
```

## Run

```sh
java -agentpath:$PWD/libhello_patch.dylib -cp . HelloPatch
```

Expected output includes:
```
hello-patch: G1CollectedHeap::name() patched — heap->name() now returns '[patched] G1'
heap->name() now returns '[patched] G1'
HELLO-PATCH-DONE
hello-patch: reverted after N name() calls
```

## Test

```sh
make test
make check    # same, prints PASS: hello-patch on success
```

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
