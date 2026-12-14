// Vtable slots used by suspend-immunity.
// SuspendThreadHandshake was renamed to SuspendThreadHandshakeClosure in JDK 26.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec SUSPEND_DO_THREAD =
    HP_SLOT_ARGS(SuspendThreadHandshake, do_thread, Thread*); // JDK <= 25
static const hp::SlotSpec SUSPEND_DO_THREAD_V2 =
    HP_SLOT_ARGS(SuspendThreadHandshakeClosure, do_thread, Thread*); // JDK 26+
