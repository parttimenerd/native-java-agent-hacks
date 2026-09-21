#include "hotpatch.h"
#include <sys/mman.h>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

TEST_CASE("scan_vtable_base finds target in middle") {
    const int N = 32;
    void* arr[N]; for (int i=0;i<N;i++) arr[i]=(void*)(uintptr_t)(0x1000+i);
    void* target = (void*)0xDEADBEEFULL;
    arr[10] = target;
    CHECK(hp::scan_vtable_base(arr, target, N, "test") == 10);
}

TEST_CASE("scan_vtable_base finds target at slot 0") {
    void* arr[8]; void* target=(void*)0xABC;
    for (int i=0;i<8;i++) arr[i]=(void*)(uintptr_t)(0x100+i);
    arr[0]=target;
    CHECK(hp::scan_vtable_base(arr, target, 8, "test") == 0);
}

TEST_CASE("scan_vtable_base finds target at last slot") {
    const int N=16; void* arr[N]; void* target=(void*)0xFFF;
    for (int i=0;i<N;i++) arr[i]=(void*)(uintptr_t)(0x200+i);
    arr[N-1]=target;
    CHECK(hp::scan_vtable_base(arr, target, N, "test") == N-1);
}

TEST_CASE("scan_vtable_base returns -1 when not found") {
    void* arr[8]; void* target=(void*)0xDEAD;
    for (int i=0;i<8;i++) arr[i]=(void*)(uintptr_t)(0x300+i);
    CHECK(hp::scan_vtable_base(arr, target, 8, "test") == -1);
}

TEST_CASE("scan_vtable_base null base returns -1") {
    CHECK(hp::scan_vtable_base(nullptr, (void*)0x1, 16, "test") == -1);
}

TEST_CASE("scan_vtable_base null target returns -1") {
    void* arr[4] = {(void*)1,(void*)2,(void*)3,(void*)4};
    CHECK(hp::scan_vtable_base(arr, nullptr, 4, "test") == -1);
}

TEST_CASE("scan_vtable_base max_scan=0 returns -1") {
    void* arr[8]; void* target=(void*)0xCAFE;
    for (int i=0;i<8;i++) arr[i]=(void*)(uintptr_t)(0x400+i);
    arr[0] = target;
    CHECK(hp::scan_vtable_base(arr, target, 0, "test") == -1);
}

TEST_CASE("scan_vtable_base max_scan=1 finds only slot 0") {
    void* arr[8]; void* target=(void*)0xBEEF;
    for (int i=0;i<8;i++) arr[i]=(void*)(uintptr_t)(0x500+i);
    arr[0] = target;
    CHECK(hp::scan_vtable_base(arr, target, 1, "test") == 0);
    arr[1] = target;
    CHECK(hp::scan_vtable_base(arr, target, 1, "test") == 0);
}

TEST_CASE("scan_vtable_base unreadable page returns -1") {
    void* p = mmap(nullptr, 4096, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    CHECK(hp::scan_vtable_base((void**)p, (void*)1, 64, "test") == -1);
    munmap(p, 4096);
}

struct Base { virtual int value() { return 1; } virtual ~Base() {} };
struct Child : Base { int value() override { return 2; } };

static int sentinel_result = 99;
static int my_value_hook(void* /*self*/) { return sentinel_result; }

TEST_CASE("patch_vtable with unknown lib: returns inactive patch") {
    using ValueFn = int(*)(void*);
    hp::AgentContext ctx("test-vtable-fail");
    struct H { static int fn(void*) { return 99; } };
    auto& p = ctx.patch_vtable<ValueFn>("no_such_lib_xyz", "__ZTV4Base", "__ZN4Base5valueEv", H::fn);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p.is_active());
    CHECK(p.orig == nullptr);
}

TEST_CASE("patch_instance_vtable redirects call for one object") {
    using ValueFn = int(*)(void*);
    Base a, b;
    hp::AgentContext ctx("test-ivtable");
    int slot = 0;
    auto& p = ctx.patch_instance_vtable(&a, slot, (void*)my_value_hook, 8);
    if (ctx.ok()) {
        CHECK(p.is_active());
        ValueFn fa = (ValueFn)(*(void***)((char*)&a))[slot];
        ValueFn fb = (ValueFn)(*(void***)((char*)&b))[slot];
        CHECK(fa(&a) == sentinel_result);
        CHECK(fb(&b) == 1);
        p.revert();
        CHECK_FALSE(p.is_active());
    }
}

TEST_CASE("patch_instance_vtable revert/apply cycle") {
    using ValueFn = int(*)(void*);
    Base obj;
    hp::AgentContext ctx("test-ivtable-cycle");
    auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)my_value_hook, 8);
    if (ctx.ok()) {
        p.revert();
        CHECK_FALSE(p.is_active());
        p.apply();
        CHECK(p.is_active());
        p.revert();
    }
}

TEST_CASE("scan_vtable_base 10k iterations no corruption") {
    const int N = 32;
    void* arr[N];
    void* target = (void*)0xCAFE;
    for (int i=0;i<N;i++) arr[i]=(void*)(uintptr_t)(0x1000+i);
    arr[15] = target;
    for (int i = 0; i < 10000; i++) {
        int slot = hp::scan_vtable_base(arr, target, N, "cycle");
        CHECK(slot == 15);
    }
}

TEST_CASE("InstanceVtablePatch prepare/patch_slot/commit staged API") {
    Base obj;
    void* orig_ptr = (*(void***)((char*)&obj))[0];

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 8));
    // slot 0 is value(), slot 1 is ~Base
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    CHECK(p.is_active());

    // The object now dispatches through the fake vtable
    using ValueFn = int(*)(void*);
    ValueFn fn = (ValueFn)(*(void***)((char*)&obj))[0];
    CHECK(fn(&obj) == sentinel_result);

    p.revert();
    CHECK_FALSE(p.is_active());
    // vtable restored — slot 0 must be the original function pointer
    CHECK((*(void***)((char*)&obj))[0] == orig_ptr);
}

TEST_CASE("InstanceVtablePatch patch_slot out of range returns false") {
    Base obj;
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    CHECK_FALSE(p.patch_slot(-1, (void*)my_value_hook));
    CHECK_FALSE(p.patch_slot(4,  (void*)my_value_hook));  // nslots=4, valid: 0..3
    CHECK_FALSE(p.patch_slot(100,(void*)my_value_hook));
    p.revert();  // safe even if no commit was called
}

TEST_CASE("InstanceVtablePatch patch_slot without prepare returns false") {
    hp::InstanceVtablePatch p;
    CHECK_FALSE(p.patch_slot(0, (void*)my_value_hook));
}

TEST_CASE("InstanceVtablePatch saved_slot returns original pointer") {
    Base obj;
    void* orig_ptr = (*(void***)((char*)&obj))[0];
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 8));
    CHECK(p.saved_slot(0) == orig_ptr);
    CHECK(p.saved_slot(-1) == nullptr);
    CHECK(p.saved_slot(8)  == nullptr);
    p.revert();
}

TEST_CASE("InstanceVtablePatch apply/revert idempotent (multiple reverts safe)") {
    Base obj;
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 8));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    p.revert();
    p.revert();  // second revert must not crash
    CHECK_FALSE(p.is_active());
}

TEST_CASE("find_vtable_slot with unknown lib returns -1") {
    hp::VtableSlot s{ "no_such_lib_xyz", "__ZTV4Base", "__ZN4Base5valueEv", "Base::value()" };
    CHECK(hp::find_vtable_slot(s) == -1);
}

TEST_CASE("find_vtable_slot with unknown method returns -1") {
    // vtable_sym in this binary — but method_sym is absent.
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    hp::VtableSlot s{ lib, "__hp_no_vtable_sym", "__hp_no_method_sym", "test" };
    CHECK(hp::find_vtable_slot(s) == -1);
}

#endif // !HOTPATCH_TEST_AGENT
