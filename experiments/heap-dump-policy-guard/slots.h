// Vtable slots used by heap-dump-policy-guard.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot HEAPDUMP_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12HeapDumpDCmd",
    "__ZN12HeapDumpDCmd7executeE10DCmdSourceP10JavaThread",
    "HeapDumpDCmd::execute(DCmdSource, JavaThread*)"
};
