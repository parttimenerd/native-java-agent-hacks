// Vtable slots used by jit-logger.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::SlotSpec C2COMPILER_COMPILE_METHOD =
    HP_SLOT_ARGS(C2Compiler, compile_method, ciEnv);
