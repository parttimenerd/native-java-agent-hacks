/*
 * aarch64_stubs.h — generate the replacement bodies for the patched Math.*
 * methods as raw aarch64 machine code.
 *
 * Each stub is entered exactly like HotSpot's own interpreter method entry
 * (see templateInterpreterGenerator_aarch64.cpp):
 *
 *   x20 (esp)   Java expression stack: arg0 at [x20], arg1 at [x20, #8]
 *   x19         sender SP — must be moved back into sp before returning
 *   x12         Method* being invoked (untouched, needed by the tail-jump)
 *   lr          return address
 *   result      int → w0, double → d0
 *
 * The stubs are leaf code: they never build a frame and never call C, so they
 * only clobber x0, x1, x9, x10 and d0. Every stub first bumps the method's
 * call counter (a plain load/add/store — racy, but good enough for a display).
 */
#pragma once

#include "math_live.h" // StubInputs, StubSet, build_stubs()
