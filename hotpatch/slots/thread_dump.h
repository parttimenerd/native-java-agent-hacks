/*
 * hotpatch/slots/thread_dump.h — VtableSlot descriptors for thread dump commands.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

// Entry point for `jcmd <pid> Thread.print` (all sources: AttachAPI, MBean,
// internal).
// ← used by experiments/thread-dump-annotator, experiments/attach-audit
inline const VtableSlot THREADDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV14ThreadDumpDCmd",
    2,
    "__ZN14ThreadDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpDCmd::execute(DCmdSource, JavaThread*)"
};

// Handler for `jcmd <pid> Thread.dump_to_file <file>`.
// ← used by experiments/thread-dump-to-file-guard, experiments/attach-audit
inline const VtableSlot THREADDUMP_TO_FILE_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV20ThreadDumpToFileDCmd",
    2,
    "__ZN20ThreadDumpToFileDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpToFileDCmd::execute(DCmdSource, JavaThread*)"
};

// VM operation that performs the real thread dump after the DCmd schedules it.
// ← used by experiments/thread-dump-spy
inline const VtableSlot VM_THREADDUMP_DOIT = {
    "libjvm",
    "__ZTV13VM_ThreadDump",
    0,
    "__ZN13VM_ThreadDump4doitEv",
    "VM_ThreadDump::doit()"
};

} // namespace slots
} // namespace hp
