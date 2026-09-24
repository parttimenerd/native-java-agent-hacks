// Vtable slots used by exception-suppressor.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec ASYNC_EXCEPTION_DO_THREAD =
    HP_SLOT_ARGS(AsyncExceptionHandshake, do_thread, Thread*);
