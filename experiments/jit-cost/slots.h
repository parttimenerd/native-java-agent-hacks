// Vtable slots used by jit-cost.
#pragma once
#include "../../hotpatch/hotpatch.h"

// C1 compiler: base class Compiler::compile_method(ciEnv*, ciMethod*, int,
// bool, DirectiveSet*).  HP_SLOT_ARGS pins the ciEnv overload (there is also a
// no-arg Compilation::compile_method we must not match).
static const hp::SlotSpec C1_COMPILE_METHOD = HP_SLOT_ARGS(Compiler, compile_method, ciEnv);

// C2 compiler: C2Compiler::compile_method(same signature).  Distinct vtable
// from Compiler — both are patched so all tiers are covered.
static const hp::SlotSpec C2_COMPILE_METHOD = HP_SLOT_ARGS(C2Compiler, compile_method, ciEnv);
