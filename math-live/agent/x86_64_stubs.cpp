/*
 * x86_64_stubs.cpp — machine-code generator for the math-live stubs.
 * See x86_64_stubs.h for the register contract.
 *
 * Page layout (one 4 KB page per method; absolute addresses are embedded as
 * 64-bit immediates, so no literal pool is needed):
 *
 *   0x000  stub for MODE_NORMAL        (each stub fits its 0x80-byte slot)
 *   0x080  stub for MODE_RETURN_ZERO
 *   0x100  stub for MODE_SWAPPED       (min/max only)
 */

#include "x86_64_stubs.h"

#include <cstring>
#include <initializer_list>

namespace ml {
namespace {

constexpr size_t kSlotBytes = 0x80; // one stub slot

// A tiny x86_64 assembler: raw byte emission, one helper per instruction form.
struct Asm {
    uint8_t* p;
    bool overflow = false; // a stub ran past its slot

    void bytes(std::initializer_list<uint8_t> b) {
        for (uint8_t v : b)
            *p++ = v;
    }
    void imm64(uint64_t v) {
        std::memcpy(p, &v, 8);
        p += 8;
    }

    void movabs_r10(const void* addr) { // REX.WB B8+2
        bytes({0x49, 0xBA});
        imm64((uint64_t)addr);
    }
    void movabs_r11(const void* addr) { // REX.WB B8+3
        bytes({0x49, 0xBB});
        imm64((uint64_t)addr);
    }
    void ret() { bytes({0xC3}); }

    // (*calls)++ via LOCK INC QWORD PTR [r10]
    void count_call(const void* calls) {
        movabs_r10(calls);
        bytes({0xF0, 0x49, 0xFF, 0x02});
    }
    void mov_eax_arg0() { bytes({0x8B, 0x44, 0x24, 0x08}); }          // mov eax,[rsp+8]
    void mov_r11d_arg1() { bytes({0x44, 0x8B, 0x5C, 0x24, 0x10}); }   // mov r11d,[rsp+16]
    void cmp_eax_r11d() { bytes({0x44, 0x39, 0xD8}); }                // cmp eax,r11d
    void cmov_eax_r11d(uint8_t cc) { bytes({0x41, 0x0F, cc, 0xC3}); } // cmovCC eax,r11d
    void mov_r11d_eax() { bytes({0x41, 0x89, 0xC3}); }                // mov r11d,eax
    void neg_r11d() { bytes({0x41, 0xF7, 0xDB}); }                    // neg r11d
    void test_eax_eax() { bytes({0x85, 0xC0}); }
    void xor_eax_eax() { bytes({0x31, 0xC0}); }
    void xorps_xmm0() { bytes({0x0F, 0x57, 0xC0}); }                        // xmm0 = +0.0
    void movsd_xmm0_arg0() { bytes({0xF2, 0x0F, 0x10, 0x44, 0x24, 0x08}); } // movsd xmm0,[rsp+8]
    void roundsd_floor() { bytes({0x66, 0x0F, 0x3A, 0x0B, 0xC0, 0x09}); }   // roundsd xmm0,xmm0,9
};

constexpr uint8_t CC_G = 0x4F; // cmovg: take r11d when eax > r11d  (→ min)
constexpr uint8_t CC_L = 0x4C; // cmovl: take r11d when eax < r11d  (→ max)
constexpr uint8_t CC_S = 0x48; // cmovs: take r11d when eax < 0     (→ abs)

// Pad to the start of the next stub slot with INT3 (never executed).
void* begin_slot(Asm& a, uint8_t* page, size_t slot) {
    uint8_t* start = page + slot * kSlotBytes;
    if (a.p > start) a.overflow = true;
    while (a.p < start)
        *a.p++ = 0xCC;
    return a.p;
}

// min/max: the comparison is symmetric, so the argument order is irrelevant.
void emit_min_max(Asm& a, const StubInputs& in, uint8_t cc) {
    a.count_call(in.calls);
    a.mov_eax_arg0();
    a.mov_r11d_arg1();
    a.cmp_eax_r11d();
    a.cmov_eax_r11d(cc);
    a.ret();
}

void emit_return_int_zero(Asm& a, const StubInputs& in) {
    a.count_call(in.calls);
    a.xor_eax_eax();
    a.ret();
}

void emit_return_double_zero(Asm& a, const StubInputs& in) {
    a.count_call(in.calls);
    a.xorps_xmm0();
    a.ret();
}

void emit_abs(Asm& a, const StubInputs& in) {
    a.count_call(in.calls);
    a.mov_eax_arg0();
    a.mov_r11d_eax();
    a.neg_r11d();
    a.test_eax_eax();
    a.cmov_eax_r11d(CC_S); // eax = (eax < 0) ? -eax : eax
    a.ret();
}

void emit_floor(Asm& a, const StubInputs& in) {
    a.count_call(in.calls);
    a.movsd_xmm0_arg0();
    a.roundsd_floor();
    a.ret();
}

// Math.random: if the override flag is set return the override value, else
// tail-jump into the ORIGINAL interpreter entry. rsp, rbx and r13 are exactly
// as on entry; the stub only touched the scratch registers r10/r11.
void emit_random(Asm& a, const StubInputs& in) {
    a.count_call(in.calls);
    a.movabs_r10(in.random_override);
    a.bytes({0x41, 0x80, 0x3A, 0x00}); // cmp byte [r10], 0
    a.bytes({0x75, 0x00});             // jne override (rel8 patched below)
    uint8_t* jne_rel = a.p - 1;
    a.movabs_r11(in.orig_entry);
    a.bytes({0x41, 0xFF, 0xE3}); // jmp r11
    *jne_rel = (uint8_t)(a.p - (jne_rel + 1));
    // override:
    a.movabs_r10(in.random_value);
    a.bytes({0xF2, 0x41, 0x0F, 0x10, 0x02}); // movsd xmm0,[r10]
    a.ret();
}

} // namespace

bool build_stubs(MathMethod m, uint8_t* page, const StubInputs& in, StubSet* out) {
    *out = StubSet{};
    Asm a{page};
    switch (m) {
    case MIN:
    case MAX:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_min_max(a, in, m == MIN ? CC_G : CC_L);
        out->by_mode[MODE_RETURN_ZERO] = begin_slot(a, page, 1);
        emit_return_int_zero(a, in);
        out->by_mode[MODE_SWAPPED] = begin_slot(a, page, 2);
        emit_min_max(a, in, m == MIN ? CC_L : CC_G); // min answers max and vice versa
        break;
    case ABS:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_abs(a, in);
        out->by_mode[MODE_RETURN_ZERO] = begin_slot(a, page, 1);
        emit_return_int_zero(a, in);
        break;
    case FLOOR:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_floor(a, in);
        out->by_mode[MODE_RETURN_ZERO] = begin_slot(a, page, 1);
        emit_return_double_zero(a, in);
        break;
    case RANDOM:
        out->by_mode[MODE_NORMAL] = begin_slot(a, page, 0);
        emit_random(a, in);
        break;
    default:
        return false;
    }
    // Every stub must have stayed inside the page (and its slot).
    return !a.overflow && a.p <= page + kStubPageSize;
}

} // namespace ml
