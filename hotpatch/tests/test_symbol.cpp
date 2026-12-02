#include "doctest/doctest.h"
#include "hotpatch.h"
#include "method_entry_patch.h"
#include <ctime>
#include <cstring>
#include <dlfcn.h>

// Clang uses __has_feature(address_sanitizer); GCC defines __SANITIZE_ADDRESS__.
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HP_ASAN_ACTIVE 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(HP_ASAN_ACTIVE)
#define HP_ASAN_ACTIVE 1
#endif

static long long now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

#ifdef __APPLE__
static const char* kLibC = "libSystem";
#else
static const char* kLibC = "libc";
#endif

TEST_CASE("find_symbol finds printf in libc") {
    void* sym = hp::find_symbol(kLibC, "printf");
    CHECK(sym != nullptr);
    // Under ASan, &printf resolves to an interposer stub, not the real libc symbol.
#ifndef HP_ASAN_ACTIVE
    CHECK(sym == (void*)&printf);
#endif
}

TEST_CASE("find_symbol wrong lib returns nullptr") {
    CHECK(hp::find_symbol("no_such_library_xyz", "printf") == nullptr);
}

TEST_CASE("find_symbol nonexistent symbol returns nullptr") {
    CHECK(hp::find_symbol(kLibC, "__hp_nonexistent_symbol_xyz") == nullptr);
}

TEST_CASE("find_symbol cache hit is fast") {
    hp::clear_symbol_cache();
    hp::find_symbol(kLibC, "printf");

    long long t0 = now_ns();
    for (int i = 0; i < 1000; i++)
        hp::find_symbol(kLibC, "printf");
    long long elapsed = now_ns() - t0;
    CHECK(elapsed / 1000 < 1000); // < 1 µs per cached call
}

TEST_CASE("find_symbol null lib returns nullptr") {
    CHECK(hp::find_symbol(nullptr, "printf") == nullptr);
}

TEST_CASE("find_symbol null sym returns nullptr") {
    CHECK(hp::find_symbol(kLibC, nullptr) == nullptr);
}

TEST_CASE("find_symbol repeated calls return same address") {
    void* a = hp::find_symbol(kLibC, "printf");
    void* b = hp::find_symbol(kLibC, "printf");
    CHECK(a == b);
    CHECK(a != nullptr);
}

TEST_CASE("clear_symbol_cache then re-lookup returns same address") {
    void* a = hp::find_symbol(kLibC, "printf");
    hp::clear_symbol_cache();
    void* b = hp::find_symbol(kLibC, "printf");
    CHECK(a == b);
    CHECK(a != nullptr);
}

TEST_CASE("clear_symbol_cache multiple times: no crash") {
    hp::clear_symbol_cache();
    hp::clear_symbol_cache();
    // after clearing twice, normal lookup still works
    CHECK(hp::find_symbol(kLibC, "printf") != nullptr);
}

TEST_CASE("find_symbol multiple different symbols all resolve correctly") {
    void* sym_printf = hp::find_symbol(kLibC, "printf");
    void* sym_malloc = hp::find_symbol(kLibC, "malloc");
    void* sym_free = hp::find_symbol(kLibC, "free");
    CHECK(sym_printf != nullptr);
    CHECK(sym_malloc != nullptr);
    CHECK(sym_free != nullptr);
    // All three must be distinct addresses
    CHECK(sym_printf != sym_malloc);
    CHECK(sym_printf != sym_free);
    CHECK(sym_malloc != sym_free);
    // Addresses match standard libc symbols — not true under ASan (interposer wrappers)
#ifndef HP_ASAN_ACTIVE
    CHECK(sym_malloc == (void*)&malloc);
    CHECK(sym_free == (void*)&free);
#endif
}

TEST_CASE("find_symbol cache stress: 500 lookups across 3 symbols return consistent results") {
    hp::clear_symbol_cache();
    void* expected_printf = hp::find_symbol(kLibC, "printf");
    void* expected_malloc = hp::find_symbol(kLibC, "malloc");
    void* expected_free = hp::find_symbol(kLibC, "free");
    const char* syms[3] = {"printf", "malloc", "free"};
    void* exp[3] = {expected_printf, expected_malloc, expected_free};
    for (int i = 0; i < 500; i++) {
        int idx = i % 3;
        CHECK(hp::find_symbol(kLibC, syms[idx]) == exp[idx]);
    }
}

TEST_CASE("find_symbol miss is cached: second miss call does not crash") {
    hp::clear_symbol_cache();
    void* a = hp::find_symbol(kLibC, "__hp_absent_for_cache_test");
    void* b = hp::find_symbol(kLibC, "__hp_absent_for_cache_test");
    CHECK(a == nullptr);
    CHECK(b == nullptr); // second call hits cached miss, not re-scan
}

TEST_CASE("find_resolve_jmethod_id is null-safe when libjvm is not loaded") {
    auto resolver = hp::find_resolve_jmethod_id();
    CHECK(resolver == nullptr);
}

TEST_CASE("resolve_jmethod_id symbol candidates include checked and unchecked variants") {
    size_t count = 0;
    auto candidates = hp::resolve_jmethod_id_symbol_candidates(count);

    REQUIRE(candidates != nullptr);
    CHECK(count == 4);
    CHECK(std::strcmp(candidates[0], "__ZN6Method26checked_resolve_jmethod_idEP10_jmethodID") == 0);
    CHECK(std::strcmp(candidates[1], "_ZN6Method26checked_resolve_jmethod_idEP10_jmethodID") == 0);
    CHECK(std::strcmp(candidates[2], "__ZN6Method19resolve_jmethod_idEP10_jmethodID") == 0);
    CHECK(std::strcmp(candidates[3], "_ZN6Method19resolve_jmethod_idEP10_jmethodID") == 0);
}

TEST_CASE("find_local_symbol resolves an exported symbol and reports its size") {
    size_t size = 12345;
    void* sym = hp::find_local_symbol(kLibC, "printf", &size);
    REQUIRE(sym != nullptr);
#ifndef __APPLE__
    CHECK(size > 0); // st_size from .symtab/.dynsym
#else
    CHECK(size == 0); // macOS delegates to find_symbol: size unavailable
#endif
#ifndef HP_ASAN_ACTIVE
    CHECK(sym == hp::find_symbol(kLibC, "printf"));
#endif
}

TEST_CASE("find_local_symbol misses and null arguments return nullptr") {
    size_t size = 99;
    CHECK(hp::find_local_symbol(kLibC, "__hp_nonexistent_symbol_xyz", &size) == nullptr);
    CHECK(size == 0);
    CHECK(hp::find_local_symbol("no_such_library_xyz", "printf") == nullptr);
    CHECK(hp::find_local_symbol(nullptr, "printf") == nullptr);
    CHECK(hp::find_local_symbol(kLibC, nullptr) == nullptr);
}

TEST_CASE("exec_page is RW until sealed, then RX") {
    void* page = hp::exec_page_alloc(4096);
    REQUIRE(page != nullptr);
    ((unsigned char*)page)[0] = 0xC3; // ret (x86_64); never executed here
    CHECK(hp::exec_page_seal(page, 4096));
    hp::exec_page_free(page, 4096);
}
