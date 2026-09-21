// Vtable slots used by heap-dumper-seam-probe.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot VM_HEAP_DUMPER_DOIT = {
    "libjvm",
    "__ZTV13VM_HeapDumper",
    "__ZN13VM_HeapDumper4doitEv",
    "VM_HeapDumper::doit()"
};
