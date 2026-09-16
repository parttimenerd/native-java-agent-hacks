#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace hp {

// Build a tiny aarch64 interpreter-entry replacement stub for a void Java
// method. The stub:
//   1. loads a pointer to an atomic uint64_t counter from an inline literal
//   2. increments the counter
//   3. restores SP from x19, matching HotSpot's interpreter-entry leaf pattern
//   4. returns immediately
//
// Intended use: replace Method::_i2i_entry / _from_interpreted_entry for
// interpreter-only experiments on aarch64 macOS.
inline void* build_void_counter_stub(uint8_t* page,
                                     size_t code_off,
                                     std::atomic<uint64_t>* counter) {
    auto emit = [](uint32_t** p, uint32_t insn) {
        *(*p)++ = insn;
    };
    auto ldr_x10_lit = [](int offset_words) {
        return 0x58000000u | ((uint32_t)(offset_words & 0x7ffff) << 5) | 10u;
    };

    constexpr uint32_t kLdrX9FromX10 = 0xF9400149u; // LDR X9, [X10]
    constexpr uint32_t kAddX9One     = 0x91000529u; // ADD X9, X9, #1
    constexpr uint32_t kStrX9ToX10   = 0xF9000149u; // STR X9, [X10]
    constexpr uint32_t kMovSpFromX19 = 0x9100027Fu; // ADD SP, X19, #0
    constexpr uint32_t kRet          = 0xD65F03C0u; // RET
    constexpr uint32_t kNop          = 0xD503201Fu;

    uint32_t* p = reinterpret_cast<uint32_t*>(page + code_off);
    uint64_t* literal = reinterpret_cast<uint64_t*>(page + code_off + 0x40);
    *literal = reinterpret_cast<uint64_t>(counter);

    int words = static_cast<int>((reinterpret_cast<uint8_t*>(literal) -
                                  reinterpret_cast<uint8_t*>(p)) / 4);
    emit(&p, ldr_x10_lit(words));
    emit(&p, kLdrX9FromX10);
    emit(&p, kAddX9One);
    emit(&p, kStrX9ToX10);
    emit(&p, kMovSpFromX19);
    emit(&p, kRet);
    while ((reinterpret_cast<uintptr_t>(p) & 0x7u) != 0) emit(&p, kNop);
    return page + code_off;
}

} // namespace hp