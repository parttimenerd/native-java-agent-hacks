/*
 * x86_64_stubs.h — generate the replacement bodies for the patched Math.*
 * methods as raw x86_64 machine code.
 *
 * Each stub is entered exactly like HotSpot's own interpreter method entry
 * (see templateInterpreterGenerator_x86.cpp / TemplateTable::invokestatic):
 *
 *   [rsp]       return address (pushed by the caller's invoke bytecode, or by
 *               the i2c adapter)
 *   [rsp+8]     last-pushed argument (Java expression stack); a second int
 *               argument is at [rsp+16]; a double occupies [rsp+8] (low slot)
 *   r13         sender SP == rsp+8 (rbcp in the caller) — rsp is restored from
 *               it on return
 *   rbx         Method* being invoked (untouched, needed by the tail-jump)
 *   result      int → eax, double → xmm0
 *
 * Returning is a plain RET: it pops the return address and leaves rsp == r13,
 * which is exactly what the interpreter's remove_activation does (leave; pop
 * ret; mov rsp, r13; jmp ret). The caller's return entry re-derives its own
 * expression-stack pointer from the frame's last_sp slot and pushes eax/xmm0
 * according to the callee's result type, so no argument popping is needed.
 *
 * The stubs are leaf code: no frame, no calls, they only clobber eax, r10,
 * r11 and xmm0. Every stub first bumps the method's call counter (LOCK INC).
 */
#pragma once

#include "math_live.h" // StubInputs, StubSet, build_stubs()
