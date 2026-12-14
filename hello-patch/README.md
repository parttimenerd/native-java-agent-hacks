# hello-patch

Minimal JVMTI agent that demonstrates `hp::InstanceVtablePatch` — patching one
object's vtable slot without touching the shared class vtable.

## What it does

Intercepts `G1CollectedHeap::name()` on the live heap singleton
(`Universe::_collectedHeap`). Once patched, `heap->name()` returns
`"[patched] G1"` instead of `"G1"`.

On `VMInit` the agent installs the patch and proves it by calling `name()` the
way HotSpot does — load the heap object's vptr, call through the patched slot —
and logs the result. `HelloPatch.java` then runs a full GC and queries the GC
MXBeans, so many *other* virtual calls go through the heap's private vtable
copy (a crash would mean the copy is incomplete). On `VMDeath` (or
`Agent_OnUnload`) the agent restores the original vptr and logs how many times
the replacement ran.

Only G1 is supported. With another collector (e.g. `-XX:+UseSerialGC`) the heap
object is not a `G1CollectedHeap`; the agent logs
`heap is not a G1CollectedHeap ... not patching` and installs nothing. The make
targets pass `-XX:+UseG1GC` explicitly, because the JVM picks Serial on small
machines.

## Technique

`hp::InstanceVtablePatch` — per-object vptr swap:

1. Allocate a private copy of the heap object's vtable (including the two
   Itanium-ABI words before slot 0: offset-to-top and RTTI).
2. Overwrite slot N (`G1CollectedHeap::name() const`, found by demangled-name
   scan) in the copy with the hook.
3. Redirect `heap_obj->vptr` to the copy.
4. The original shared vtable is never touched.

A `thread_local` buffer in the replacement function makes `name()` safe to call
concurrently without heap allocation.

The standalone `vtable_demo` binary (`vtable_demo.cpp`) demonstrates the same
steps on a plain C++ class, without a JVM, and checks the results.

## Build

```sh
make        # builds build/libhello_patch.{dylib,so} + build/HelloPatch.class + build/vtable_demo
```

## Run

```sh
java -XX:+UseG1GC -agentpath:$PWD/build/libhello_patch.dylib -cp build HelloPatch
```

Expected output includes:
```
hello-patch: G1CollectedHeap::name() patched — heap->name() now returns '[patched] G1'
HELLO-PATCH-DONE
hello-patch: reverted after N name() calls
```

Agent option `quiet` suppresses everything but errors (`=verbose` / `=trace`
add hotpatch debug output).

## Test

```sh
make test     # runs vtable_demo and the agent with full output
make check    # same, asserted; prints PASS: hello-patch on success
```

## Verified on

SapMachine 25 and 26 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
