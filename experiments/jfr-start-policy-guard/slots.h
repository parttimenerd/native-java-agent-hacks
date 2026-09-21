// Vtable slots used by jfr-start-policy-guard.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot JFR_START_DCMD_EXECUTE = {
    "libjvm",
    "__ZTV27JfrStartFlightRecordingDCmd",
    "__ZN7JfrDCmd7executeE10DCmdSourceP10JavaThread",
    "JfrStartFlightRecordingDCmd::execute(DCmdSource, JavaThread*)"
};
