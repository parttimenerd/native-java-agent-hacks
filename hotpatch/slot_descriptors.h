/*
 * slot_descriptors.h — canonical hp::VtableSlot table for all native-java-agent-hacks agents.
 *
 * Every descriptor carries the expected slot index, the mangled method symbol used to
 * verify (and auto-recover) the slot at runtime, and a human-readable description for
 * diagnostics.  Slot numbers are valid for SapMachine 25 aarch64 macOS.
 *
 * Usage:
 *   #include "hotpatch/slot_descriptors.h"
 *   hp::InstanceVtablePatch p;
 *   p.apply(thread, hp::slots::JAVATHREAD_NAME, (void*)my_fn, 35);
 *
 * Bulk verification at startup:
 *   for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++)
 *       hp::find_vtable_slot(hp::slots::ALL_SLOTS[i]);
 */

#pragma once

#include "hotpatch.h"

namespace hp {
namespace slots {

// ── JavaThread ─────────────────────────────────────────────────────────────────

inline const VtableSlot JAVATHREAD_IS_HIDDEN = {
    "libjvm",
    "__ZTV10JavaThread",
    10,
    "__ZNK6Thread28is_hidden_from_external_viewEv",
    "JavaThread::is_hidden_from_external_view()"
};

inline const VtableSlot JAVATHREAD_NAME = {
    "libjvm",
    "__ZTV10JavaThread",
    22,
    "__ZNK10JavaThread4nameEv",
    "JavaThread::name()"
};

// ── G1CollectedHeap ────────────────────────────────────────────────────────────

inline const VtableSlot G1HEAP_COLLECT = {
    "libjvm",
    "__ZTV15G1CollectedHeap",
    23,
    "__ZN15G1CollectedHeap7collectEN7GCCause5CauseE",
    "G1CollectedHeap::collect(GCCause::Cause)"
};

inline const VtableSlot G1HEAP_DO_FULL = {
    "libjvm",
    "__ZTV15G1CollectedHeap",
    24,
    "__ZN15G1CollectedHeap18do_full_collectionEb",
    "G1CollectedHeap::do_full_collection(bool)"
};

// ── VM operations ──────────────────────────────────────────────────────────────

inline const VtableSlot VMOP_G1_COLLECT_FOR_ALLOC_DOIT = {
    "libjvm",
    "__ZTV25VM_G1CollectForAllocation",
    0,
    "__ZN25VM_G1CollectForAllocation4doitEv",
    "VM_G1CollectForAllocation::doit()"
};

inline const VtableSlot VMOP_G1_COLLECT_FULL_DOIT = {
    "libjvm",
    "__ZTV16VM_G1CollectFull",
    0,
    "__ZN16VM_G1CollectFull4doitEv",
    "VM_G1CollectFull::doit()"
};

// ── defaultStream ──────────────────────────────────────────────────────────────

inline const VtableSlot DEFAULT_STREAM_WRITE = {
    "libjvm",
    "__ZTV13defaultStream",
    1,
    "__ZN13defaultStream5writeEPKcm",
    "defaultStream::write(const char*, size_t)"
};

// ── VM_Operation ───────────────────────────────────────────────────────────────

inline const VtableSlot VM_OPERATION_DOIT_PROLOGUE = {
    "libjvm",
    "__ZTV12VM_Operation",
    1,
    "__ZN12VM_Operation13doit_prologueEv",
    "VM_Operation::doit_prologue()"
};

inline const VtableSlot VM_OPERATION_DOIT_EPILOGUE = {
    "libjvm",
    "__ZTV12VM_Operation",
    2,
    "__ZN12VM_Operation13doit_epilogueEv",
    "VM_Operation::doit_epilogue()"
};

// ── ThreadDumpDCmd ────────────────────────────────────────────────────────────

// Entry point for `jcmd <pid> Thread.print` (all sources: AttachAPI, MBean,
// internal).  NOTE: JavaThread::print_on(outputStream*) is slot 26 but is
// DEAD code in JDK 25 thread-dump paths — Thread.print formats per-thread
// text via static helpers (Threads::print_on / ThreadsSMRSupport) inside
// VM_PrintThreads, which has no per-thread virtual hook.  Patching this dcmd
// is the reachable choke point.
// ← used by experiments/thread-dump-annotator
inline const VtableSlot THREADDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV14ThreadDumpDCmd",
    2,
    "__ZN14ThreadDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpDCmd::execute(DCmdSource, JavaThread*)"
};

// Handler for `jcmd <pid> Thread.dump_to_file <file>` — same DCmd hierarchy,
// same execute() slot as other DCmdWithParser subclasses.
// ← used by experiments/thread-dump-to-file-guard
inline const VtableSlot THREADDUMP_TO_FILE_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV20ThreadDumpToFileDCmd",
    2,
    "__ZN20ThreadDumpToFileDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpToFileDCmd::execute(DCmdSource, JavaThread*)"
};

// ── C2Compiler ────────────────────────────────────────────────────────────────

// Single choke-point at which C2 asks "do I have a hand-written assembly
// intrinsic for this method?".  Returning false disables ALL C2 intrinsics.
// ← used by experiments/intrinsic-killer
inline const VtableSlot C2COMPILER_IS_INTRINSIC_SUPPORTED = {
    "libjvm",
    "__ZTV10C2Compiler",
    1,
    "__ZN10C2Compiler22is_intrinsic_supportedERK12methodHandle",
    "C2Compiler::is_intrinsic_supported(methodHandle)"
};

// ── SuspendThreadHandshake ────────────────────────────────────────────────────

// Delivers JVMTI SuspendThread to one thread.  Runs ON the target thread at
// its next safepoint poll; the stock implementation spins until ResumeThread.
// ← used by experiments/suspend-immunity
// Verified slot 0 on SapMachine 21/24/25 aarch64 macOS.
// PORT NOTE (source-verified on jdk-28+13): the class was renamed to
// SuspendThreadHandshakeClosure (__ZTV29SuspendThreadHandshakeClosure) and
// do_thread() delegates to SuspendResumeManager::suspend_with_handshake() —
// this descriptor's symbol will NOT resolve on JDK >= 26 builds.
inline const VtableSlot SUSPENDTHREAD_DO_THREAD = {
    "libjvm",
    "__ZTV22SuspendThreadHandshake",
    0,
    "__ZN22SuspendThreadHandshake9do_threadEP6Thread",
    "SuspendThreadHandshake::do_thread(Thread*)"
};

// ── SystemGCDCmd ──────────────────────────────────────────────────────────────

// Handler for `jcmd <pid> GC.run` — the operator-facing explicit-GC trigger.
// ← used by experiments/system-gc-guard
inline const VtableSlot SYSTEMGC_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12SystemGCDCmd",
    2,
    "__ZN12SystemGCDCmd7executeE10DCmdSourceP10JavaThread",
    "SystemGCDCmd::execute(DCmdSource, JavaThread*)"
};

// Handler for `jcmd <pid> GC.heap_dump <file>` — the operator-facing heap dump
// entry point used by jcmd / attach API.
// ← used by experiments/heap-dump-policy-guard and heap-dump-hijack
inline const VtableSlot HEAPDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12HeapDumpDCmd",
    2,
    "__ZN12HeapDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "HeapDumpDCmd::execute(DCmdSource, JavaThread*)"
};

// VM operation that performs the real heap dump emission after the operator-
// facing DCmd has parsed arguments and scheduled the safepoint work.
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

// ── JFR diagnostic commands ───────────────────────────────────────────────────

// JFR DCmd subclasses inherit execute() from JfrDCmd on this JVM build. We keep
// per-concrete-class descriptors so agents can patch the operator-facing command
// surfaces individually while still letting runtime slot recovery verify that the
// inherited execute implementation sits at the expected slot.
inline const VtableSlot JFR_START_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV27JfrStartFlightRecordingDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrStartFlightRecordingDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

inline const VtableSlot JFR_CONFIGURE_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV30JfrConfigureFlightRecorderDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrConfigureFlightRecorderDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

inline const VtableSlot JFR_DUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV26JfrDumpFlightRecordingDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrDumpFlightRecordingDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

inline const VtableSlot JFR_STOP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV26JfrStopFlightRecordingDCmd",
    2,
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrStopFlightRecordingDCmd::execute(DCmdSource, JavaThread*) [inherited JfrDCmd::execute]"
};

// ── AsyncExceptionHandshake ───────────────────────────────────────────────────
// ← used by experiments/exception-suppressor
inline const VtableSlot ASYNC_EXCEPTION_DO_THREAD = {
    "libjvm",
    "__ZTV23AsyncExceptionHandshake",
    0,
    "__ZN23AsyncExceptionHandshake9do_threadEP6Thread",
    "AsyncExceptionHandshake::do_thread(Thread*)"
};

// ── C2Compiler::compile_method ────────────────────────────────────────────────
// ← used by experiments/jit-logger
inline const VtableSlot C2COMPILER_COMPILE_METHOD = {
    "libjvm",
    "__ZTV10C2Compiler",
    4,
    "__ZN10C2Compiler14compile_methodEP6ciEnvP8ciMethodibbP12DirectiveSet",
    "C2Compiler::compile_method(ciEnv*, ciMethod*, int, bool, bool, DirectiveSet*)"
};

// ── VM_ThreadDump ─────────────────────────────────────────────────────────────
// ← used by experiments/thread-dump-spy
inline const VtableSlot VM_THREADDUMP_DOIT = {
    "libjvm",
    "__ZTV13VM_ThreadDump",
    0,
    "__ZN13VM_ThreadDump4doitEv",
    "VM_ThreadDump::doit()"
};

// ── JfrEventThrottler ─────────────────────────────────────────────────────────
// ← used by experiments/jfr-throttle-override
inline const VtableSlot JFR_EVENT_THROTTLER_NEXT_WINDOW = {
    "libjvm",
    "__ZTV17JfrEventThrottler",
    3,
    "__ZN17JfrEventThrottler18next_window_paramsERK16JfrSamplerWindowRK16JfrSamplerParams",
    "JfrEventThrottler::next_window_params(...)"
};

// ── G1EdenPool ────────────────────────────────────────────────────────────────
// ← used by experiments/memory-pool-faker
inline const VtableSlot G1EDEN_POOL_USED_IN_BYTES = {
    "libjvm",
    "__ZTV10G1EdenPool",
    4,
    "__ZNK10G1EdenPool13used_in_bytesEv",
    "G1EdenPool::used_in_bytes()"
};

// ── All slots (for bulk verification) ─────────────────────────────────────────

inline const VtableSlot ALL_SLOTS[] = {
    JAVATHREAD_IS_HIDDEN,
    JAVATHREAD_NAME,
    THREADDUMP_DCMD_EXECUTE,
    THREADDUMP_TO_FILE_DCMD_EXECUTE,
    G1HEAP_COLLECT,
    G1HEAP_DO_FULL,
    VMOP_G1_COLLECT_FOR_ALLOC_DOIT,
    VMOP_G1_COLLECT_FULL_DOIT,
    DEFAULT_STREAM_WRITE,
    VM_OPERATION_DOIT_PROLOGUE,
    VM_OPERATION_DOIT_EPILOGUE,
    C2COMPILER_IS_INTRINSIC_SUPPORTED,
    SUSPENDTHREAD_DO_THREAD,
    SYSTEMGC_DCMD_EXECUTE,
    HEAPDUMP_DCMD_EXECUTE,
    JFR_START_DCMD_EXECUTE,
    JFR_CONFIGURE_DCMD_EXECUTE,
    JFR_DUMP_DCMD_EXECUTE,
    JFR_STOP_DCMD_EXECUTE,
    DUMPWRITER_WRITE_RAW,
    ASYNC_EXCEPTION_DO_THREAD,
    C2COMPILER_COMPILE_METHOD,
    VM_THREADDUMP_DOIT,
    JFR_EVENT_THROTTLER_NEXT_WINDOW,
    G1EDEN_POOL_USED_IN_BYTES,
};

inline constexpr int N_ALL_SLOTS = 25;

} // namespace slots
} // namespace hp
