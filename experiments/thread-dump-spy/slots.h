// Vtable slots used by thread-dump-spy.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec VM_THREADDUMP_DOIT = HP_SLOT(VM_ThreadDump, doit);
