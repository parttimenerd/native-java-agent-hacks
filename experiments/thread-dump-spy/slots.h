// Vtable slots used by thread-dump-spy.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec VM_THREADDUMP_DOIT = HP_SLOT(VM_ThreadDump, doit);
static const hp::SlotSpec VM_PRINTTHREADS_DOIT = HP_SLOT(VM_PrintThreads, doit);
static const hp::SlotSpec VM_FINDDEADLOCKS_DOIT = HP_SLOT(VM_FindDeadlocks, doit);
