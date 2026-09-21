// Vtable slots used by explicit-gc-rate-limiter.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot SYSTEMGC_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV12SystemGCDCmd",
    "__ZN12SystemGCDCmd7executeE10DCmdSourceP10JavaThread",
    "SystemGCDCmd::execute(DCmdSource, JavaThread*)"
};
