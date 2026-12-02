#pragma once

// Architecture-dispatch for interpreter-entry replacement stubs.
// Agents include this header instead of the arch-specific ones directly.

#ifdef __aarch64__
#include "aarch64_method_stubs.h"
#else
#include "x86_64_method_stubs.h"
#endif
