#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <sys/mman.h>
#include <unistd.h>

TEST_CASE("make_writable on read-only mmap page succeeds") {
    void* p = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    REQUIRE(hp::make_writable(p, 4096));
    *(volatile int*)p = 42;
    CHECK(*(int*)p == 42);
    munmap(p, 4096);
}

TEST_CASE("make_writable with unaligned address succeeds") {
    void* p = mmap(nullptr, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    void* unaligned = (char*)p + 7;
    CHECK(hp::make_writable(unaligned, 64));
    munmap(p, 8192);
}

TEST_CASE("make_writable with null address returns false") {
    CHECK_FALSE(hp::make_writable(nullptr, 64));
}

TEST_CASE("restore_protection and make_writable round-trip") {
    void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    CHECK(hp::make_writable(p, 4096));
#ifdef __APPLE__
    CHECK(hp::restore_protection(p, 4096, VM_PROT_READ | VM_PROT_WRITE));
#else
    CHECK(hp::restore_protection(p, 4096, PROT_READ | PROT_WRITE));
#endif
    munmap(p, 4096);
}

TEST_CASE("write_ptr_atomic writes value") {
    void* arr[4] = {};
    void* val = (void*)0xDEADBEEFULL;
    hp::detail::atomic_store_ptr(&arr[1], val);
    CHECK(arr[1] == val);
}

#include "hotpatch/method_entry_patch.h"

TEST_CASE("derive_method_flags_offset_from: structural cross-check") {
    // JDK 25/26-like: _vtable_index, _access_flags, _flags, _intrinsic_id
    CHECK(hp::derive_method_flags_offset_from(44, 40, 52) == 48);
    // JDK 21-like: _access_flags, _vtable_index
    CHECK(hp::derive_method_flags_offset_from(40, 44, 52) == 48);
    // neighbours disagree (gap before _intrinsic_id) -> fail closed
    CHECK(hp::derive_method_flags_offset_from(44, 40, 56) == -1);
    CHECK(hp::derive_method_flags_offset_from(44, 40, 48) == -1);
    // missing fields
    CHECK(hp::derive_method_flags_offset_from(-1, 40, 52) == -1);
    CHECK(hp::derive_method_flags_offset_from(44, -1, 52) == -1);
    CHECK(hp::derive_method_flags_offset_from(44, 40, -1) == -1);
    // misaligned
    CHECK(hp::derive_method_flags_offset_from(45, 40, 53) == -1);
}
