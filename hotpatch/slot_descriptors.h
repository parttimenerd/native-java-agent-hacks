/*
 * slot_descriptors.h — aggregator of all hp::VtableSlot descriptors.
 *
 * This file is the authoritative collection used by the hotpatch test suite
 * for bulk verification (ALL_SLOTS[] / N_ALL_SLOTS). Individual agents should
 * NOT include this file — instead each experiment directory contains a thin
 * slots.h that includes only the sub-headers it needs:
 *
 *   experiments/<name>/slots.h  →  hotpatch/slots/<subsystem>.h
 *
 * Sub-headers live in hotpatch/slots/ organised by vtable class:
 *   javathread.h    JavaThread virtuals
 *   g1.h            G1 heap + VM-op virtuals
 *   heap_dump.h     HeapDump DCmd + VM_HeapDumper + DumpWriter
 *   system_gc.h     SystemGCDCmd
 *   thread_dump.h   ThreadDump/ThreadDumpToFile DCmd + VM_ThreadDump
 *   jfr.h           JFR DCmd + JfrEventThrottler
 *   compiler.h      C2Compiler virtuals
 *   misc.h          defaultStream, VM_Operation, Suspend/AsyncException
 *
 * Slot numbers are valid for SapMachine 25 aarch64 macOS.
 *
 * Usage for bulk verification at startup:
 *   #include "hotpatch/slot_descriptors.h"
 *   for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++)
 *       hp::find_vtable_slot(hp::slots::ALL_SLOTS[i]);
 */

#pragma once

#include "hotpatch.h"
#include "slots/javathread.h"
#include "slots/g1.h"
#include "slots/heap_dump.h"
#include "slots/system_gc.h"
#include "slots/thread_dump.h"
#include "slots/jfr.h"
#include "slots/compiler.h"
#include "slots/misc.h"

namespace hp {
namespace slots {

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
    G1EDEN_POOL_GET_MEMORY_USAGE,
    JFR_SAFEPOINT_WRITE_DOIT,
    JFR_SAFEPOINT_CLEAR_DOIT,
};

inline constexpr int N_ALL_SLOTS = 27;

} // namespace slots
} // namespace hp
