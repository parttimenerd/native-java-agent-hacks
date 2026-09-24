// Vtable slot used by this agent.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec HEAPDUMP_DCMD_EXECUTE =
    HP_SLOT_ARGS(HeapDumpDCmd, execute, DCmdSource, JavaThread*);
