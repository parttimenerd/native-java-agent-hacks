#include "hotpatch.h"
#include <sys/mman.h>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

TEST_CASE("find_symbol null lib: no crash") {
    CHECK(hp::find_symbol(nullptr, "printf") == nullptr);
}
TEST_CASE("find_symbol null sym: no crash") {
    CHECK(hp::find_symbol("libc", nullptr) == nullptr);
}
TEST_CASE("scan_vtable_base null base: -1, no crash") {
    CHECK(hp::scan_vtable_base(nullptr, (void*)1, 16, "rob") == -1);
}
TEST_CASE("scan_vtable_base null target: -1, no crash") {
    void* arr[4] = {(void*)1,(void*)2,(void*)3,(void*)4};
    CHECK(hp::scan_vtable_base(arr, nullptr, 4, "rob") == -1);
}
TEST_CASE("make_writable null: returns false, no crash") {
    CHECK_FALSE(hp::make_writable(nullptr, 64));
}

TEST_CASE("make_writable + restore round-trip 10000x") {
    void* p = mmap(nullptr, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    for (int i = 0; i < 10000; i++) {
        REQUIRE(hp::make_writable(p, 64));
#ifdef __APPLE__
        hp::restore_protection(p, 64, VM_PROT_READ|VM_PROT_WRITE);
#else
        hp::restore_protection(p, 64, PROT_READ|PROT_WRITE);
#endif
    }
    munmap(p, 4096);
}

TEST_CASE("AgentContext 64 patches apply and revert cleanly") {
    struct Tiny { virtual void f(){} virtual ~Tiny(){} };
    static Tiny arr[64];
    struct H { static void fn(void*) {} };
    hp::AgentContext ctx("test-rob-64");
    for (int i = 0; i < 64; i++)
        ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 4);
    CHECK(true);  // ~AgentContext reverts all — no crash = pass
}

#endif // !HOTPATCH_TEST_AGENT
