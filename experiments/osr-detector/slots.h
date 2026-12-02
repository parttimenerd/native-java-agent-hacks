// Vtable slots used by osr-detector.
#pragma once
#include "../../hotpatch/hotpatch.h"

// C1: base-class Compiler::compile_method(ciEnv*, ciMethod*, int, bool,
// DirectiveSet*).  HP_SLOT_ARGS pins the ciEnv overload.
static const hp::SlotSpec OSR_C1_COMPILE_METHOD = HP_SLOT_ARGS(Compiler, compile_method, ciEnv);

// C2: C2Compiler::compile_method(same signature).  Distinct vtable.
static const hp::SlotSpec OSR_C2_COMPILE_METHOD = HP_SLOT_ARGS(C2Compiler, compile_method, ciEnv);
