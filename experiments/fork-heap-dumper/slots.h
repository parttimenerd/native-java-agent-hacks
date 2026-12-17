// Vtable slot used by this agent.
#pragma once
#include "../../hotpatch/hotpatch.h"

// VM_HeapDumper::doit() — runs in the VM thread at a safepoint.
static const hp::SlotSpec VM_HEAP_DUMPER_DOIT = HP_SLOT(VM_HeapDumper, doit);
