// Vtable slots used by jfr-start-policy-guard.
#pragma once
#include "../../hotpatch/hotpatch.h"

// The JFR dcmd does not override execute() — the vtable slot points to the
// inherited JfrDCmd::execute implementation.
static const hp::SlotSpec JFR_START_DCMD_EXECUTE =
    HP_SLOT_INHERITED_ARGS(JfrStartFlightRecordingDCmd, JfrDCmd, execute, DCmdSource, JavaThread*);
