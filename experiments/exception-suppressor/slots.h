// Vtable slots used by exception-suppressor.
// AsyncExceptionHandshake was renamed to AsyncExceptionHandshakeClosure in JDK 26.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec ASYNC_EXCEPTION_DO_THREAD =
    HP_SLOT_ARGS(AsyncExceptionHandshake, do_thread, Thread*); // JDK ≤25
static const hp::SlotSpec ASYNC_EXCEPTION_DO_THREAD_V2 =
    HP_SLOT_ARGS(AsyncExceptionHandshakeClosure, do_thread, Thread*); // JDK 26+
