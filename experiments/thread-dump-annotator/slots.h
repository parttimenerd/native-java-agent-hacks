// Vtable slots used by thread-dump-annotator.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot THREADDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV14ThreadDumpDCmd",
    "__ZN14ThreadDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "ThreadDumpDCmd::execute(DCmdSource, JavaThread*)"
};
