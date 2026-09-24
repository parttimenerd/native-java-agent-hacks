// Vtable slots used by thread-dump-to-file-guard.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec THREADDUMP_TO_FILE_DCMD_EXECUTE =
    HP_SLOT_ARGS(ThreadDumpToFileDCmd, execute, DCmdSource, JavaThread*);
