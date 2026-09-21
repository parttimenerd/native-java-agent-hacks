// Vtable slots used by exception-suppressor.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot ASYNC_EXCEPTION_DO_THREAD = {
    "libjvm",
    "__ZTV23AsyncExceptionHandshake",
    "__ZN23AsyncExceptionHandshake9do_threadEP6Thread",
    "AsyncExceptionHandshake::do_thread(Thread*)"
};
