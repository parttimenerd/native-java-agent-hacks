// Vtable slots used by jfr-gz-writer.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec JFR_SAFEPOINT_WRITE_DOIT = HP_SLOT(JfrSafepointWriteVMOperation, doit);
static const hp::SlotSpec JFR_SAFEPOINT_CLEAR_DOIT = HP_SLOT(JfrSafepointClearVMOperation, doit);
