// Vtable slots used by intrinsic-killer.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot C2COMPILER_IS_INTRINSIC_SUPPORTED = {
    "libjvm",
    "__ZTV10C2Compiler",
    "__ZN10C2Compiler22is_intrinsic_supportedERK12methodHandle",
    "C2Compiler::is_intrinsic_supported(methodHandle)"
};
