// Vtable slots used by explicit-gc-rate-limiter.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec SYSTEMGC_DCMD_EXECUTE =
    HP_SLOT_ARGS(SystemGCDCmd, execute, DCmdSource, JavaThread*);
