// Vtable slots used by intrinsic-killer.
#pragma once
#include "../../hotpatch/hotpatch.h"

// Disambiguate the overloaded is_intrinsic_supported: the & anchor selects the
// single-argument overload is_intrinsic_supported(methodHandle const&).
static const hp::SlotSpec C2COMPILER_IS_INTRINSIC_SUPPORTED =
    HP_SLOT_ARGS(C2Compiler, is_intrinsic_supported, methodHandle const&);
