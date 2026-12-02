#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace hp {

// Build a tiny x86_64 interpreter-entry replacement stub for a void Java
// method. The stub:
//   1. atomically increments a uint64_t counter via LOCK INC [rax]
//   2. returns to the template interpreter via RET
//
// On x86_64 HotSpot, _i2i_entry / _from_interpreted_entry are called with
// a plain CALL instruction from the template interpreter, so a plain RET
// returns correctly. The incoming frame registers (rbx = Method*, rbp =
// interpreter frame) are left untouched.
//
// Intended use: replace Method::_i2i_entry / _from_interpreted_entry for
// interpreter-only experiments on x86_64 Linux.
inline void* build_void_counter_stub(uint8_t* page, size_t code_off,
                                     std::atomic<uint64_t>* counter) {
    uint8_t* p = page + code_off;
    uint8_t* start = p;

    uintptr_t caddr = (uintptr_t)counter;

    // movabs rax, <counter_addr>  (REX.W B8 /r + 8-byte immediate)
    *p++ = 0x48;
    *p++ = 0xB8;
    for (int i = 0; i < 8; i++)
        *p++ = (uint8_t)(caddr >> (8 * i));

    // lock inc QWORD PTR [rax]  (F0 48 FF 00)
    *p++ = 0xF0;
    *p++ = 0x48;
    *p++ = 0xFF;
    *p++ = 0x00;

    // ret
    *p++ = 0xC3;

    return start;
}

} // namespace hp
