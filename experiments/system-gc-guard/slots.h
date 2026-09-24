// Vtable slots used by system-gc-guard.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec SYSTEMGC_DCMD_EXECUTE =
    HP_SLOT_ARGS(SystemGCDCmd, execute, DCmdSource, JavaThread*);
