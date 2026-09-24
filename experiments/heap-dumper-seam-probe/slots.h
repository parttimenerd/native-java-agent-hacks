// Vtable slot used by this agent.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec VM_HEAP_DUMPER_DOIT = HP_SLOT(VM_HeapDumper, doit);
