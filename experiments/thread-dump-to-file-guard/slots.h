// Vtable slots used by thread-dump-to-file-guard.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot THREADDUMP_TO_FILE_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV20ThreadDumpToFileDCmd",
    "__ZN20ThreadDumpToFileDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpToFileDCmd::execute(DCmdSource, JavaThread*)"
};
