// Vtable slots used by gc-phase-tracer.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec VMOP_G1_COLLECT_FOR_ALLOC_DOIT = HP_SLOT(VM_G1CollectForAllocation, doit);
static const hp::SlotSpec VMOP_G1_COLLECT_FULL_DOIT = HP_SLOT(VM_G1CollectFull, doit);
