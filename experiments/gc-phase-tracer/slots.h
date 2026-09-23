// Vtable slots used by gc-phase-tracer.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot VMOP_G1_COLLECT_FOR_ALLOC_DOIT = {
    "libjvm", "__ZTV25VM_G1CollectForAllocation", "__ZN25VM_G1CollectForAllocation4doitEv",
    "VM_G1CollectForAllocation::doit()"};

static const hp::VtableSlot VMOP_G1_COLLECT_FULL_DOIT = {"libjvm", "__ZTV16VM_G1CollectFull",
                                                         "__ZN16VM_G1CollectFull4doitEv",
                                                         "VM_G1CollectFull::doit()"};
