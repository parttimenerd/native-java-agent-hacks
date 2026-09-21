// Vtable slots used by jit-logger.
#pragma once
#include "../../hotpatch/hotpatch.h"

static const hp::VtableSlot C2COMPILER_COMPILE_METHOD = {
    "libjvm",
    "__ZTV10C2Compiler",
    "__ZN10C2Compiler14compile_methodEP5ciEnvP8ciMethodibP12DirectiveSet",
    "C2Compiler::compile_method(ciEnv*, ciMethod*, int, bool, DirectiveSet*)"
};
