// Vtable slots used by thread-dump-spy.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot VM_THREADDUMP_DOIT = {
    "libjvm",
    "__ZTV13VM_ThreadDump",
    "__ZN13VM_ThreadDump4doitEv",
    "VM_ThreadDump::doit()"
};
