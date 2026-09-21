// Vtable slots used by jfr-gz-writer.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot JFR_SAFEPOINT_WRITE_DOIT = {
    "libjvm",
    "__ZTV28JfrSafepointWriteVMOperation",
    "__ZN28JfrSafepointWriteVMOperation4doitEv",
    "JfrSafepointWriteVMOperation::doit()"
};

static const hp::VtableSlot JFR_SAFEPOINT_CLEAR_DOIT = {
    "libjvm",
    "__ZTV28JfrSafepointClearVMOperation",
    "__ZN28JfrSafepointClearVMOperation4doitEv",
    "JfrSafepointClearVMOperation::doit()"
};
