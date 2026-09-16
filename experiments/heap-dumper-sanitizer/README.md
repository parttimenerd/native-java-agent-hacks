# heap-dumper-sanitizer

`heap-dumper-sanitizer` is a JVMTI research agent that hooks a lower HPROF
emission seam inside HotSpot so a real `jcmd GC.heap_dump` can still run while
selected payloads are rewritten in-stream.

Current status:

- primitive fields: sanitized
- primitive arrays: **needs work and might not work**
- object arrays / object graph: preserved

This is intentionally research code for OpenJDK / SapMachine 25 internals, not a
general-purpose or production-safe heap redactor.

## What it patches

The agent uses `hp::InlinePatch` on private `libjvm` text symbols:

- `DumperSupport::dump_field_value(AbstractDumpWriter*, char, oopDesc*, int)`
- `DumperSupport::dump_prim_array(AbstractDumpWriter*, typeArrayOopDesc*)`
- `DumperSupport::dump_object_array(AbstractDumpWriter*, objArrayOopDesc*)`

The currently kept behavior is:

- count field-value callbacks reached during `jcmd GC.heap_dump`
- classify field tags as primitive vs object/reference-like
- zero primitive field payloads in-stream
- null out object/reference field payloads in-stream
- observe primitive-array and object-array seam reachability
- forward primitive-array and object-array dumping to HotSpot unchanged

## Why this experiment exists

An earlier top-level `VM_HeapDumper::doit()` interception could suppress heap
dump behavior, but it also produced undesirable output artifacts at the
caller-requested path. This experiment moves lower in the dumper pipeline to see
whether payload rewriting can happen while the normal HPROF writer still owns the
overall dump structure and output file handling.

The important current result is that primitive field data can be sanitized at
this lower seam without crashing the JVM on the verified configuration.

## What the demo proves

The demo exercises a heap dump containing:

- primitive instance fields
- reference fields
- primitive arrays
- object arrays

The passing demo currently proves:

- primitive scalars like `long`, `int`, `short`, `char`, `boolean`, `double`
  are not present in the resulting heap dump
- referenced strings / object graph content are still present
- primitive arrays are reached by the hook, but their contents are still present
- object arrays are preserved

That means this experiment is a confirmed field-level sanitizer, not yet a full
heap-dump redactor.

## Build and test

```sh
make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/experiments/heap-dumper-sanitizer clean all check
```

Expected output includes a real heap-dump creation message and a summary like:

```text
HEAP-DUMPER-SANITIZER calls=... primitiveCalls=... objectCalls=... zeroedCalls=... primArrayCalls=... objectArrayCalls=... lastTag=... requestedExists=true requestedSize=... replyLooksReal=true tokenPresent=false pinPresent=false codePresent=false markerPresent=false ownerPresent=true arraySecretPresent=true aliasPresent=true
DEMO-PASS
```

Important interpretation of the demo flags:

- `tokenPresent=false`, `pinPresent=false`, `codePresent=false`, `markerPresent=false`:
  primitive field sanitization worked
- `ownerPresent=true`, `aliasPresent=true`:
  referenced object/string graph content is preserved
- `arraySecretPresent=true`:
  primitive arrays are still forwarded unchanged today

## Verified on

- SapMachine 25, aarch64 macOS Sequoia

## Primitive-array sanitization status

Status: **needs work and might not work**

An experimental primitive-array implementation was attempted, but it was not kept
because it did not produce correct redaction while preserving the current passing
baseline.

Attempted direction:

- re-emit primitive-array HPROF records from `replacement_dump_prim_array(...)`
- derive primitive-array `BasicType` using the internal path behind
  `DumperSupport::dump_prim_array(...)`
- rely on runtime symbols related to compact object headers, compressed class
  pointers, compressed oops base/shift, and array length metadata

Problems observed:

- the experimental path built and ran without crashing
- primitive-array secrets still remained visible in the produced dump
- both `long[]` and `byte[]` contents were still observable in the demo
- the hard part appears to be primitive-array classification / metadata decoding,
  not HPROF record serialization itself
- having matching internal symbols on this JVM build was not enough to guarantee
  correct runtime decoding
- continuing without stronger runtime validation would risk reintroducing the
  unsafe oop/klass decoding logic that had already been backed out

Practical meaning today:

- primitive fields: working
- primitive arrays: **needs work and might not work**
- object arrays: preserved
- object graph / referenced strings: preserved

## Constraints and limitations

- This is a scoped sanitizer experiment, not a complete HPROF redactor
- The active passing path guarantees only primitive-field sanitization
- Primitive-array sanitization is not currently reliable enough to claim support
- The implementation depends on patching private HotSpot internals that may move
  across JVM versions or builds
- Success depends on whether `hp::InlinePatch` can rewrite the relevant `libjvm`
  text pages on the current platform/JVM build

## Recommended next step

Any future primitive-array attempt should keep the current default path unchanged
until classification is proven on the exact target JVM.

Recommended approach:

- add temporary debug-only validation for decoded primitive-array metadata
- inspect the live type-resolution path with `lldb` / disassembly
- only re-enable custom primitive-array emission after the runtime classification
  path is verified end-to-end