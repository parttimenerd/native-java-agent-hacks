// Vtable slots used by suspend-immunity.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot SUSPENDTHREAD_DO_THREAD = {
    "libjvm",
    "__ZTV22SuspendThreadHandshake",
    "__ZN22SuspendThreadHandshake9do_threadEP6Thread",
    "SuspendThreadHandshake::do_thread(Thread*)"
};
