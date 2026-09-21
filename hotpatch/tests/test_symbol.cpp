#include "doctest/doctest.h"
#include "hotpatch.h"
#include <ctime>
#include <dlfcn.h>

static long long now_ns() {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

TEST_CASE("find_symbol finds printf in libc") {
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    void* sym = hp::find_symbol(lib, "printf");
    CHECK(sym != nullptr);
    CHECK(sym == (void*)&printf);
}

TEST_CASE("find_symbol wrong lib returns nullptr") {
    CHECK(hp::find_symbol("no_such_library_xyz", "printf") == nullptr);
}

TEST_CASE("find_symbol nonexistent symbol returns nullptr") {
#ifdef __APPLE__
    CHECK(hp::find_symbol("libSystem", "__hp_nonexistent_symbol_xyz") == nullptr);
#else
    CHECK(hp::find_symbol("libc", "__hp_nonexistent_symbol_xyz") == nullptr);
#endif
}

TEST_CASE("find_symbol cache hit is fast") {
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    hp::clear_symbol_cache();
    hp::find_symbol(lib, "printf");

    long long t0 = now_ns();
    for (int i = 0; i < 1000; i++) hp::find_symbol(lib, "printf");
    long long elapsed = now_ns() - t0;
    CHECK(elapsed / 1000 < 1000);  // < 1 µs per cached call
}

TEST_CASE("find_symbol null lib returns nullptr") {
    CHECK(hp::find_symbol(nullptr, "printf") == nullptr);
}

TEST_CASE("find_symbol null sym returns nullptr") {
#ifdef __APPLE__
    CHECK(hp::find_symbol("libSystem", nullptr) == nullptr);
#else
    CHECK(hp::find_symbol("libc", nullptr) == nullptr);
#endif
}

TEST_CASE("find_symbol repeated calls return same address") {
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    void* a = hp::find_symbol(lib, "printf");
    void* b = hp::find_symbol(lib, "printf");
    CHECK(a == b);
    CHECK(a != nullptr);
}
