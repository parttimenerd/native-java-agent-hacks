// Vtable slots used by thread-dump-annotator.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec THREADDUMP_DCMD_EXECUTE =
    HP_SLOT_ARGS(ThreadDumpDCmd, execute, DCmdSource, JavaThread*);
