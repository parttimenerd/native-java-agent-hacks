/*
 * hotpatch/slots/compiler.h — VtableSlot descriptors for C2 compiler virtuals.
 * Verified on SapMachine 25 aarch64 macOS.
 */
#pragma once
#include "../hotpatch.h"

namespace hp {
namespace slots {

// Single choke-point at which C2 asks "do I have a hand-written assembly
// intrinsic for this method?". Returning false disables ALL C2 intrinsics.
// ← used by experiments/intrinsic-killer
inline const VtableSlot C2COMPILER_IS_INTRINSIC_SUPPORTED = {
    "libjvm",
    "__ZTV10C2Compiler",
    1,
    "__ZN10C2Compiler22is_intrinsic_supportedERK12methodHandle",
    "C2Compiler::is_intrinsic_supported(methodHandle)"
};

// ← used by experiments/jit-logger
inline const VtableSlot C2COMPILER_COMPILE_METHOD = {
    "libjvm",
    "__ZTV10C2Compiler",
    4,
    "__ZN10C2Compiler14compile_methodEP5ciEnvP8ciMethodibP12DirectiveSet",
    "C2Compiler::compile_method(ciEnv*, ciMethod*, int, bool, DirectiveSet*)"
};

} // namespace slots
} // namespace hp
