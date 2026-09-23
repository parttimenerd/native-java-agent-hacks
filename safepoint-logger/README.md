# safepoint-logger

A JVMTI agent that logs every JVM VM operation (safepoint) with its name,
duration in milliseconds, and the thread that triggered it.

## Output

```
[safepoint] G1TryInitiateConcMark 0.304ms thread=Java: VM Thread
[safepoint] G1CollectForAllocation 0.208ms thread=Java: VM Thread
[safepoint] G1CollectFull 0.761ms thread=Java: VM Thread
```

## Technique

`VMThread::evaluate_operation(VM_Operation*)` is patched with a 16-byte
inline trampoline written directly into libjvm `__TEXT`:

```
; at evaluate_operation entry (libjvm __TEXT):
ldr x9, #8          ; load replacement address
br  x9              ; jump to replacement_eval_op
.quad <replacement> ; 8-byte address of the C++ replacement function
```

A bounce stub is allocated in a `vm_allocate(RX)` page to reconstruct
the original function:

```
; bounce stub (vm_allocate page):
<original 16 bytes>      ; the overwritten prolog instructions
ldr x9, #8              ; load return address
br  x9                  ; jump back to evaluate_operation+16
.quad <fn+16>            ; resume in libjvm after the trampoline
```

The replacement function:
1. Reads `op->name()` from vtable slot 8 of the `VM_Operation` object.
2. Records the start time via `clock_gettime(CLOCK_MONOTONIC)`.
3. Calls the original via the bounce stub.
4. Computes elapsed time and writes a line to stdout with `write(2)` (async-signal-safe).
5. Reverts the patch on `VMDeath` and agent unload/removal.

`VM_Operation::name()` is at vtable slot 8 on SapMachine 25 aarch64
(confirmed at runtime against the live vtable).

## Build

```sh
make all
```

## Test

```sh
make test
```

Expected output includes `[safepoint]` lines for G1 GC operations and
`SafepointLoggerDemo done`.

## Platform

SapMachine / OpenJDK 25 aarch64 macOS Sequoia.
