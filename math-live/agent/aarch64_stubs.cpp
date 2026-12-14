/*
 * aarch64_stubs.cpp — machine-code generator for the math-live stubs.
 * See aarch64_stubs.h for the register contract.
 *
 * Page layout (one 4 KB page per method):
 *
 *   0x000  stub for MODE_NORMAL        (≤ 32 instructions each)
 *   0x080  stub for MODE_RETURN_ZERO
 *   0x100  stub for MODE_SWAPPED       (min/max only)
 *   0x200  literal pool: pointers loaded PC-relative by the stubs
 */

#include "aarch64_stubs.h"

#include <cstring>

namespace ml {
namespace {

constexpr size_t kSlotBytes = 0x80; // one stub slot
constexpr size_t kPoolOffset = 0x200;

// Literal pool entries (index into the uint64_t array at kPoolOffset).
enum Literal { LIT_CALLS = 0, LIT_RANDOM_OVERRIDE, LIT_RANDOM_VALUE, LIT_ORIG_ENTRY };

// Register numbers used below.
constexpr int X0 = 0, X1 = 1, X9 = 9, X10 = 10, X19 = 19, X20 = 20, SP = 31;

// Condition codes for CSEL.
constexpr int COND_GE = 0xA, COND_LT = 0xB, COND_GT = 0xC;

// A tiny aarch64 assembler: each method appends one 32-bit instruction.
struct Asm {
    uint32_t* p;
    const uint64_t* pool;
    bool overflow = false; // a stub ran past its slot

    void emit(uint32_t insn) { *p++ = insn; }

    // LDR Xt, <literal pool entry>  (PC-relative, ±1 MB)
    void ldr_literal(int xt, Literal lit) {
        ptrdiff_t delta = (const uint8_t*)&pool[lit] - (const uint8_t*)p;
        emit(0x58000000u | ((uint32_t)((delta / 4) & 0x7ffff) << 5) | (uint32_t)xt);
    }
    void ldr_x(int xt, int xn) { emit(0xF9400000u | ((uint32_t)xn << 5) | (uint32_t)xt); }
    void str_x(int xt, int xn) { emit(0xF9000000u | ((uint32_t)xn << 5) | (uint32_t)xt); }
    void ldrb_w(int wt, int xn) { emit(0x39400000u | ((uint32_t)xn << 5) | (uint32_t)wt); }
    void ldr_w(int wt, int xn, int byte_off) { // LDR Wt, [Xn, #byte_off]
        emit(0xB9400000u | ((uint32_t)(byte_off / 4) << 10) | ((uint32_t)xn << 5) | (uint32_t)wt);
    }
    void ldr_d(int dt, int xn, int byte_off) { // LDR Dt, [Xn, #byte_off]
        emit(0xFD400000u | ((uint32_t)(byte_off / 8) << 10) | ((uint32_t)xn << 5) | (uint32_t)dt);
    }
    void add_x_imm(int xd, int xn, int imm12) {
        emit(0x91000000u | ((uint32_t)imm12 << 10) | ((uint32_t)xn << 5) | (uint32_t)xd);
    }
    void movz_x(int xd, uint16_t imm) { emit(0xD2800000u | ((uint32_t)imm << 5) | (uint32_t)xd); }
    void neg_w(int wd, int wm) { emit(0x4B0003E0u | ((uint32_t)wm << 16) | (uint32_t)wd); }
    void cmp_w(int wn, int wm) { emit(0x6B00001Fu | ((uint32_t)wm << 16) | ((uint32_t)wn << 5)); }
    void cmp_w_zero(int wn) { emit(0x7100001Fu | ((uint32_t)wn << 5)); }
    void csel_w(int wd, int wn, int wm, int cond) {
        emit(0x1A800000u | ((uint32_t)wm << 16) | ((uint32_t)cond << 12) | ((uint32_t)wn << 5) |
             (uint32_t)wd);
    }
    void frintm_d0() { emit(0x1E654000u); }    // FRINTM D0, D0   (floor)
    void movi_d0_zero() { emit(0x6F00E400u); } // MOVI V0.2D, #0  (d0 = +0.0)
    void fmov_d0_half() { emit(0x1E6C1000u); } // FMOV D0, #0.5
    void br(int xn) { emit(0xD61F0000u | ((uint32_t)xn << 5)); }
    void ret() { emit(0xD65F03C0u); }

    // ── Composite sequences shared by every stub ─────────────────────────────

    // (*calls)++ — not atomic, the counter is display-only.
    void count_call() {
        ldr_literal(X10, LIT_CALLS);
        ldr_x(X9, X10);
        add_x_imm(X9, X9, 1);
        str_x(X9, X10);
    }
    // Return to the caller exactly like an interpreted method would: restore
    // the sender's SP from x19 and return through lr.
    void interp_return() {
        add_x_imm(SP, X19, 0); // MOV SP, X19 (ORR cannot target SP)
        ret();
    }
};

// Pad to the start of the next stub slot (NOP sled, never executed).
void* begin_slot(Asm& a, uint8_t* page, size_t slot) {
    uint32_t* start = (uint32_t*)(page + slot * kSlotBytes);
    if (a.p > start) a.overflow = true;
    while (a.p < start)
        a.emit(0xD503201Fu); // NOP
    return a.p;
}

// min/max: [x20] holds the last-pushed argument, [x20+8] the first one; the
// comparison is symmetric so the order does not matter.
void emit_min_max(Asm& a, int cond) {
    a.count_call();
    a.ldr_w(X0, X20, 0);
    a.ldr_w(X1, X20, 8);
    a.cmp_w(X0, X1);
    a.csel_w(X0, X0, X1, cond); // w0 = (w0 <cond> w1) ? w0 : w1
    a.interp_return();
}

void emit_return_int_zero(Asm& a) {
    a.count_call();
    a.movz_x(X0, 0);
    a.interp_return();
}

void emit_return_double_zero(Asm& a) {
    a.count_call();
    a.movi_d0_zero();
    a.interp_return();
}

void emit_abs(Asm& a) {
    a.count_call();
    a.ldr_w(X0, X20, 0);
    a.neg_w(X1, X0);
    a.cmp_w_zero(X0);
    a.csel_w(X0, X0, X1, COND_GE); // w0 = (w0 >= 0) ? w0 : -w0
    a.interp_return();
}

void emit_floor(Asm& a) {
    a.count_call();
    a.ldr_d(0, X20, 0);
    a.frintm_d0();
    a.interp_return();
}

// Math.random: if the override flag is set return the override value,
// otherwise tail-jump into the ORIGINAL interpreter entry so the real
// Math.random runs (the registers are still exactly as on entry: the stub has
// only touched scratch registers x9/x10).
void emit_random(Asm& a) {
    a.count_call();
    a.ldr_literal(X10, LIT_RANDOM_OVERRIDE);
    a.ldrb_w(X9, X10); // atomic<bool> is a single byte
    uint32_t* cbnz = a.p;
    a.emit(0); // placeholder: CBNZ w9, override
    a.ldr_literal(X10, LIT_ORIG_ENTRY);
    a.br(X10);
    // override:
    int delta = (int)(a.p - cbnz);
    *cbnz = 0x35000000u | ((uint32_t)(delta & 0x7ffff) << 5) | (uint32_t)X9; // CBNZ W9
    a.ldr_literal(X10, LIT_RANDOM_VALUE);
    a.ldr_d(0, X10, 0);
    a.interp_return();
}

} // namespace

bool build_stubs(MathMethod m, uint8_t* page, const StubInputs& in, StubSet* out) {
    *out = StubSet{};
    uint64_t* pool = (uint64_t*)(page + kPoolOffset);
    pool[LIT_CALLS] = (uint64_t)in.calls;
    pool[LIT_RANDOM_OVERRIDE] = (uint64_t)in.random_override;
    pool[LIT_RANDOM_VALUE] = (uint64_t)in.random_value;
    pool[LIT_ORIG_ENTRY] = (uint64_t)in.orig_entry;

    Asm a{(uint32_t*)page, pool};
    switch (m) {
    case MIN:
    case MAX:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_min_max(a, m == MIN ? COND_LT : COND_GT);
        out->by_mode[MODE_RETURN_ZERO] = begin_slot(a, page, 1);
        emit_return_int_zero(a);
        out->by_mode[MODE_SWAPPED] = begin_slot(a, page, 2);
        emit_min_max(a, m == MIN ? COND_GT : COND_LT); // min answers max and vice versa
        break;
    case ABS:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_abs(a);
        out->by_mode[MODE_RETURN_ZERO] = begin_slot(a, page, 1);
        emit_return_int_zero(a);
        break;
    case FLOOR:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_floor(a);
        out->by_mode[MODE_RETURN_ZERO] = begin_slot(a, page, 1);
        emit_return_double_zero(a);
        break;
    case RANDOM:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_random(a);
        break;
    default:
        return false;
    }
    // Every stub must have stayed inside its slot, before the literal pool.
    return !a.overflow && (uint8_t*)a.p <= page + kPoolOffset;
}

} // namespace ml
