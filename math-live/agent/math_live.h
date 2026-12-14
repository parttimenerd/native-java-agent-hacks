/*
 * math_live.h — vocabulary shared by the math-live agent's translation units:
 *
 *   math_live_agent.cpp — JVMTI lifecycle, Method* surgery, /control commands
 *   aarch64_stubs.cpp / x86_64_stubs.cpp — machine-code stubs that replace the
 *                         Math.* bodies (one is built per architecture)
 *   http_server.cpp     — tiny loopback HTTP server (BSD sockets)
 *   ui_html.h           — the embedded browser UI served at GET /
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ml {

// The intercepted java.lang.Math methods (index into every per-method array).
enum MathMethod : int { MIN = 0, MAX, RANDOM, ABS, FLOOR, N_METHODS };

// Patch modes selectable from the UI / POST /control. Not every method offers
// every mode: SWAPPED exists only for min/max, Math.random has no modes at all
// (it is controlled by the separate "override" flag instead).
enum Mode : int { MODE_NORMAL = 0, MODE_RETURN_ZERO = 1, MODE_SWAPPED = 2, N_MODES };

constexpr size_t kStubPageSize = 4096;

// Addresses the generated code reads at run time. The stubs embed these
// pointers in a literal pool at the end of the stub page.
struct StubInputs {
    std::atomic<int64_t>* calls;              // per-method call counter
    const std::atomic<bool>* random_override; // Math.random only
    const std::atomic<double>* random_value;  // Math.random only
    void* orig_entry;                         // original interpreter entry (_i2i_entry)
};

// One entry point per Mode; nullptr where the method does not offer that mode.
struct StubSet {
    void* by_mode[N_MODES] = {};
};

// Write the stubs for `m` into `page` (kStubPageSize bytes, already writable)
// and return their entry points. Returns false if the method is unknown.
bool build_stubs(MathMethod m, uint8_t* page, const StubInputs& in, StubSet* out);

} // namespace ml
