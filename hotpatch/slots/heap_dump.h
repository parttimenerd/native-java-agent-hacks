/*
 * hotpatch/slots/heap_dump.h — VtableSlot descriptors for heap dump operations.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

// Handler for `jcmd <pid> GC.heap_dump <file>` — the operator-facing heap dump
// entry point used by jcmd / attach API.
// ← used by experiments/heap-dump-policy-guard, heap-dump-redactor, heap-dump-hijack
inline const VtableSlot HEAPDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12HeapDumpDCmd",
    2,
    "__ZN12HeapDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "HeapDumpDCmd::execute(DCmdSource, JavaThread*)"
};

// VM operation that performs the real heap dump emission after the operator-
// facing DCmd has parsed arguments and scheduled the safepoint work.
// ← used by experiments/heap-dumper-sanitizer, experiments/heap-dumper-seam-probe
inline const VtableSlot VM_HEAP_DUMPER_DOIT = {
    "libjvm",
    "__ZTV13VM_HeapDumper",
    0,
    "__ZN13VM_HeapDumper4doitEv",
    "VM_HeapDumper::doit()"
};

// DumpWriter::write_raw — all heap dump data passes through this single choke-
// point regardless of parallelism (workers call write_raw on their own
// DumpWriter instance, but all instances share this vtable).
// Signature: (AbstractDumpWriter* this, const void* buf, size_t len)
// ← used by experiments/heap-dumper-sanitizer
inline const VtableSlot DUMPWRITER_WRITE_RAW = {
    "libjvm",
    "__ZTV10DumpWriter",
    2,
    "__ZN18AbstractDumpWriter9write_rawEPKvm",
    "AbstractDumpWriter::write_raw(const void*, size_t)"
};

} // namespace slots
} // namespace hp
