// Vtable slots used by suspend-immunity.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec SUSPENDTHREAD_DO_THREAD =
    HP_SLOT_ARGS(SuspendThreadHandshake, do_thread, Thread*);
