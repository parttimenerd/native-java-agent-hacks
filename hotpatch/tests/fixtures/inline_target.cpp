#include <cstdint>

extern "C" __attribute__((noinline)) int hp_inline_fixture_target() {
    volatile int seed = 40;
    volatile int delta = 2;
    return seed + delta;
}