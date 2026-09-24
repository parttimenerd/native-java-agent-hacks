#include "hotpatch.h"
#include <sys/mman.h>
#include <dlfcn.h>
#include <string>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

TEST_CASE("scan_vtable_base finds target in middle") {
    const int N = 32;
    void* arr[N];
    for (int i = 0; i < N; i++)
        arr[i] = (void*)(uintptr_t)(0x1000 + i);
    void* target = (void*)0xDEADBEEFULL;
    arr[10] = target;
    CHECK(hp::scan_vtable_base(arr, target, N, "test") == 10);
}

TEST_CASE("scan_vtable_base finds target at slot 0") {
    void* arr[8];
    void* target = (void*)0xABC;
    for (int i = 0; i < 8; i++)
        arr[i] = (void*)(uintptr_t)(0x100 + i);
    arr[0] = target;
    CHECK(hp::scan_vtable_base(arr, target, 8, "test") == 0);
}

TEST_CASE("scan_vtable_base finds target at last slot") {
    const int N = 16;
    void* arr[N];
    void* target = (void*)0xFFF;
    for (int i = 0; i < N; i++)
        arr[i] = (void*)(uintptr_t)(0x200 + i);
    arr[N - 1] = target;
    CHECK(hp::scan_vtable_base(arr, target, N, "test") == N - 1);
}

TEST_CASE("scan_vtable_base returns -1 when not found") {
    void* arr[8];
    void* target = (void*)0xDEAD;
    for (int i = 0; i < 8; i++)
        arr[i] = (void*)(uintptr_t)(0x300 + i);
    CHECK(hp::scan_vtable_base(arr, target, 8, "test") == -1);
}

TEST_CASE("scan_vtable_base null base returns -1") {
    CHECK(hp::scan_vtable_base(nullptr, (void*)0x1, 16, "test") == -1);
}

TEST_CASE("scan_vtable_base null target returns -1") {
    void* arr[4] = {(void*)1, (void*)2, (void*)3, (void*)4};
    CHECK(hp::scan_vtable_base(arr, nullptr, 4, "test") == -1);
}

TEST_CASE("scan_vtable_base max_scan=0 returns -1") {
    void* arr[8];
    void* target = (void*)0xCAFE;
    for (int i = 0; i < 8; i++)
        arr[i] = (void*)(uintptr_t)(0x400 + i);
    arr[0] = target;
    CHECK(hp::scan_vtable_base(arr, target, 0, "test") == -1);
}

TEST_CASE("scan_vtable_base max_scan=1 finds only slot 0") {
    void* arr[8];
    void* target = (void*)0xBEEF;
    for (int i = 0; i < 8; i++)
        arr[i] = (void*)(uintptr_t)(0x500 + i);
    arr[0] = target;
    CHECK(hp::scan_vtable_base(arr, target, 1, "test") == 0);
    arr[1] = target;
    CHECK(hp::scan_vtable_base(arr, target, 1, "test") == 0);
}

TEST_CASE("scan_vtable_base unreadable page returns -1") {
    void* p = mmap(nullptr, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    CHECK(hp::scan_vtable_base((void**)p, (void*)1, 64, "test") == -1);
    munmap(p, 4096);
}

struct Base {
    virtual int value() { return 1; }
    virtual ~Base() {}
};
struct Child : Base {
    int value() override { return 2; }
};

static int sentinel_result = 99;
static int my_value_hook(void* /*self*/) {
    return sentinel_result;
}

struct VtableFixtureLibrary {
    using CreateFn = void* (*)();
    using DestroyFn = void (*)(void*);
    using ValueFn = int (*)(void*);

    void* handle = nullptr;
    CreateFn create = nullptr;
    DestroyFn destroy = nullptr;
    ValueFn value = nullptr;
    const char* image_path = nullptr;
    std::string image_name;
    std::string lookup_key;

    VtableFixtureLibrary() {
#ifdef HP_VTABLE_FIXTURE_PATH
        handle = dlopen(HP_VTABLE_FIXTURE_PATH, RTLD_NOW | RTLD_LOCAL);
        if (!handle) return;
        create = reinterpret_cast<CreateFn>(dlsym(handle, "hp_vtable_fixture_create"));
        destroy = reinterpret_cast<DestroyFn>(dlsym(handle, "hp_vtable_fixture_destroy"));
        value = reinterpret_cast<ValueFn>(dlsym(handle, "hp_vtable_fixture_value"));
        if (!value) return;
        Dl_info info{};
        if (dladdr(reinterpret_cast<void*>(value), &info) != 0) {
            image_path = info.dli_fname;
            if (image_path) {
                std::string full(image_path);
                size_t slash = full.rfind('/');
                image_name = (slash == std::string::npos) ? full : full.substr(slash + 1);
            }
        }
#endif
    }

    ~VtableFixtureLibrary() {
        if (handle) dlclose(handle);
    }
};

static std::string resolve_vtable_fixture_lookup_key(const VtableFixtureLibrary& fixture) {
    std::string candidates[3];
    int n = 0;
    if (fixture.image_path) candidates[n++] = fixture.image_path;
    if (!fixture.image_name.empty()) candidates[n++] = fixture.image_name;
    if (!fixture.image_name.empty()) candidates[n++] = std::string("@rpath/") + fixture.image_name;
    for (int i = 0; i < n; i++) {
        if (hp::find_symbol(candidates[i].c_str(), "hp_vtable_fixture_value") != nullptr) {
            return candidates[i];
        }
    }
    return {};
}

static int fixture_vtable_hook(void* /*self*/) {
    return 1234;
}

TEST_CASE("patch_vtable with unknown lib: returns inactive patch") {
    using ValueFn = int (*)(void*);
    hp::AgentContext ctx("test-vtable-fail");
    struct H {
        static int fn(void*) { return 99; }
    };
    auto& p =
        ctx.patch_vtable<ValueFn>("no_such_lib_xyz", "__ZTV4Base", "__ZN4Base5valueEv", H::fn);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p.is_active());
    CHECK(p.orig == nullptr);
}

TEST_CASE("patch_vtable apply/revert/re-apply cycle on fixture library") {
    using PatchFn = int (*)(void*);
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.create != nullptr);
    REQUIRE(fixture.destroy != nullptr);
    REQUIRE(fixture.value != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());

    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    void* obj = fixture.create();
    REQUIRE(obj != nullptr);
    CHECK(fixture.value(obj) == 11);

    hp::AgentContext ctx("test-vtable-fixture-cycle");
    auto& p = ctx.patch_vtable<PatchFn>(fixture.lookup_key.c_str(), "__ZTV13HPFixtureBase",
                                        "__ZN13HPFixtureBase5valueEv", fixture_vtable_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.orig != nullptr);

    CHECK(fixture.value(obj) == 1234);
    CHECK(p.orig(obj) == 11);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(fixture.value(obj) == 11);

    bool reapplied = p.apply();
    if (reapplied) {
        CHECK(p.is_active());
        CHECK(fixture.value(obj) == 1234);
        CHECK(p.orig(obj) == 11);
    } else {
        CHECK_FALSE(p.is_active());
        CHECK(fixture.value(obj) == 11);
    }

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(fixture.value(obj) == 11);

    fixture.destroy(obj);
}

TEST_CASE("patch_vtable registry entry deactivates and reactivates without growing count") {
    using PatchFn = int (*)(void*);
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.create != nullptr);
    REQUIRE(fixture.destroy != nullptr);
    REQUIRE(fixture.value != nullptr);

    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    void* obj = fixture.create();
    REQUIRE(obj != nullptr);

    hp::AgentContext ctx("test-vtable-fixture-registry");
    auto& p = ctx.patch_vtable<PatchFn>(fixture.lookup_key.c_str(), "__ZTV13HPFixtureBase",
                                        "__ZN13HPFixtureBase5valueEv", fixture_vtable_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.slot_ptr != nullptr);

    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    void* slot_key = p.slot_ptr;
    int count_after_init = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        count_after_init = r.count;
        int matches = 0;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_key) {
                matches++;
                CHECK(r.entries[i].type == hp::detail::PatchType::Vtable);
                CHECK(r.entries[i].active);
                CHECK(r.entries[i].orig_addr == (void*)p.orig);
                CHECK(r.entries[i].repl_addr == (void*)fixture_vtable_hook);
                CHECK(std::string(r.entries[i].sym) == std::string("__ZTV13HPFixtureBase"));
            }
        }
        CHECK(matches == 1);
    }

    p.revert();
    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == count_after_init);
        int matches = 0;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_key) {
                matches++;
                CHECK_FALSE(r.entries[i].active);
                CHECK(r.entries[i].orig_addr == (void*)p.orig);
                CHECK(r.entries[i].repl_addr == (void*)fixture_vtable_hook);
            }
        }
        CHECK(matches == 1);
    }

    bool reapplied = p.apply();
    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == count_after_init);
        int matches = 0;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_key) {
                matches++;
                CHECK(r.entries[i].active == reapplied);
                CHECK(r.entries[i].orig_addr == (void*)p.orig);
                CHECK(r.entries[i].repl_addr == (void*)fixture_vtable_hook);
            }
        }
        CHECK(matches == 1);
    }

    CHECK(fixture.value(obj) == (reapplied ? 1234 : 11));
    fixture.destroy(obj);
}

TEST_CASE("patch_vtable repeated apply while active is a no-op") {
    using PatchFn = int (*)(void*);
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.create != nullptr);
    REQUIRE(fixture.destroy != nullptr);
    REQUIRE(fixture.value != nullptr);

    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    void* obj = fixture.create();
    REQUIRE(obj != nullptr);

    hp::AgentContext ctx("test-vtable-double-apply");
    auto& p = ctx.patch_vtable<PatchFn>(fixture.lookup_key.c_str(), "__ZTV13HPFixtureBase",
                                        "__ZN13HPFixtureBase5valueEv", fixture_vtable_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.slot_ptr != nullptr);

    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    void* slot_key = p.slot_ptr;
    int count_after_init = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        count_after_init = r.count;
    }

    REQUIRE(p.apply());
    CHECK(p.is_active());
    CHECK(fixture.value(obj) == 1234);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == count_after_init);
        int matches = 0;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_key) {
                matches++;
                CHECK(r.entries[i].active);
            }
        }
        CHECK(matches == 1);
    }

    fixture.destroy(obj);
}

TEST_CASE("patch_instance_vtable redirects call for one object") {
    using ValueFn = int (*)(void*);
    Base a, b;
    hp::AgentContext ctx("test-ivtable");
    int slot = 0;
    auto& p = ctx.patch_instance_vtable(&a, slot, (void*)my_value_hook, 4);
    if (ctx.ok()) {
        CHECK(p.is_active());
        ValueFn fa = (ValueFn)(*(void***)((char*)&a))[slot];
        // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
        ValueFn fb = (ValueFn)(*(void***)((char*)&b))[slot];
        CHECK(fa(&a) == sentinel_result);
        CHECK(fb(&b) == 1);
        p.revert();
        CHECK_FALSE(p.is_active());
    }
}

TEST_CASE("patch_instance_vtable revert/apply cycle") {
    Base obj;
    hp::AgentContext ctx("test-ivtable-cycle");
    auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)my_value_hook, 4);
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
    for (int i = 0; i < N; i++)
        arr[i] = (void*)(uintptr_t)(0x1000 + i);
    arr[15] = target;
    for (int i = 0; i < 10000; i++) {
        int slot = hp::scan_vtable_base(arr, target, N, "cycle");
        CHECK(slot == 15);
    }
}

TEST_CASE("InstanceVtablePatch prepare/patch_slot/commit staged API") {
    Base obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_ptr = (*(void***)((char*)&obj))[0];

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    // slot 0 is value(), slot 1 is ~Base
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    CHECK(p.is_active());

    // The object now dispatches through the fake vtable
    using ValueFn = int (*)(void*);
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
    REQUIRE(p.prepare(&obj, 3));
    CHECK_FALSE(p.patch_slot(-1, (void*)my_value_hook));
    CHECK_FALSE(p.patch_slot(4, (void*)my_value_hook)); // nslots=4, valid: 0..3
    CHECK_FALSE(p.patch_slot(100, (void*)my_value_hook));
    p.revert(); // safe even if no commit was called
}

TEST_CASE("InstanceVtablePatch patch_slot without prepare returns false") {
    hp::InstanceVtablePatch p;
    CHECK_FALSE(p.patch_slot(0, (void*)my_value_hook));
}

TEST_CASE("InstanceVtablePatch commit without any patched slots is a no-op") {
    Base obj;
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Assign) - object has a vtable, vptr is set
    void** orig_vptr = *(void***)&obj;

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    p.commit(&obj);

    CHECK_FALSE(p.is_active());
    CHECK(*(void***)&obj == orig_vptr);
    p.revert();
    CHECK(*(void***)&obj == orig_vptr);
}

TEST_CASE("InstanceVtablePatch saved_slot returns original pointer") {
    Base obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_ptr = (*(void***)((char*)&obj))[0];
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    CHECK(p.saved_slot(0) == orig_ptr);
    CHECK(p.saved_slot(-1) == nullptr);
    CHECK(p.saved_slot(8) == nullptr);
    p.revert();
}

TEST_CASE("InstanceVtablePatch saved_slot remains available after revert for staged metadata") {
    Base obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_ptr = (*(void***)((char*)&obj))[0];

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    p.revert();

    CHECK(p.saved_slot(0) == orig_ptr);
}

TEST_CASE("InstanceVtablePatch apply/revert idempotent (multiple reverts safe)") {
    Base obj;
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    p.revert();
    p.revert(); // second revert must not crash
    CHECK_FALSE(p.is_active());
}

TEST_CASE("InstanceVtablePatch repeated apply while active is a no-op") {
    Base obj;
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    REQUIRE(p.is_active());

    void** active_vptr = *(void***)&obj;
    REQUIRE(p.apply());
    CHECK(p.is_active());
    CHECK(*(void***)&obj == active_vptr);

    using ValueFn = int (*)(void*);
    ValueFn fn = (ValueFn)(*(void***)((char*)&obj))[0];
    CHECK(fn(&obj) == sentinel_result);

    p.revert();
}

TEST_CASE("InstanceVtablePatch prepare twice does not replace staged vtable copy") {
    Base obj;
    hp::InstanceVtablePatch p;

    REQUIRE(p.prepare(&obj, 4));
    void* first_saved = p.saved_slot(0);
    REQUIRE(first_saved != nullptr);

    CHECK_FALSE(p.prepare(&obj, 4));
    CHECK(p.saved_slot(0) == first_saved);
}

TEST_CASE(
    "InstanceVtablePatch commit on different object leaves original object patch state unchanged") {
    Base obj1;
    Child obj2;
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Assign) - vptr set by the C++ runtime
    void** obj1_orig_vptr = *(void***)&obj1;
    void** obj2_orig_vptr = *(void***)&obj2;

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj1, 4));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj2);

    CHECK_FALSE(p.is_active());
    CHECK(*(void***)&obj1 == obj1_orig_vptr);
    CHECK(*(void***)&obj2 == obj2_orig_vptr);
}

TEST_CASE("InstanceVtablePatch staged prepare after revert can be reused on same object") {
    Base obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_ptr = (*(void***)((char*)&obj))[0];

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    REQUIRE(p.is_active());
    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK((*(void***)((char*)&obj))[0] == orig_ptr);

    CHECK_FALSE(p.prepare(&obj, 4));
    REQUIRE(p.apply());
    CHECK(p.is_active());
    using ValueFn = int (*)(void*);
    ValueFn fn = (ValueFn)(*(void***)((char*)&obj))[0];
    CHECK(fn(&obj) == sentinel_result);
    p.revert();
}

TEST_CASE("InstanceVtablePatch patching back to original before commit stays a no-op") {
    Base obj;
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Assign) - vptr set by the C++ runtime
    void** orig_vptr = *(void***)&obj;
    void* orig_slot0 = orig_vptr[0];

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    REQUIRE(p.patch_slot(0, orig_slot0));
    p.commit(&obj);

    CHECK_FALSE(p.is_active());
    CHECK(*(void***)&obj == orig_vptr);
}

TEST_CASE("find_vtable_slot with unknown lib returns -1") {
    hp::VtableSlot s{"no_such_lib_xyz", "__ZTV4Base", "__ZN4Base5valueEv", "Base::value()"};
    CHECK(hp::find_vtable_slot(s) == -1);
}

TEST_CASE("find_vtable_slot with unknown method returns -1") {
    // vtable_sym in this binary — but method_sym is absent.
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    hp::VtableSlot s{lib, "__hp_no_vtable_sym", "__hp_no_method_sym", "test"};
    CHECK(hp::find_vtable_slot(s) == -1);
}

// Two independent instances of the same class must have independent vtable copies
// after instance patching: patching one object must not affect the other.
TEST_CASE("patch_instance_vtable two objects get independent vtable copies") {
    Base a, b;
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Assign) - vptr set by the C++ runtime
    void* orig_vptr = *(void***)&a;
    REQUIRE(*(void***)&b == orig_vptr); // same class, same shared vtable

    hp::AgentContext ctx("test-ivtable-two-objects");
    auto& pa = ctx.patch_instance_vtable(&a, 0, (void*)my_value_hook, 4);
    REQUIRE(ctx.ok());
    REQUIRE(pa.is_active());

    // a has a copy-on-write vtable; b still points to the shared one.
    CHECK(*(void***)&a != *(void***)&b);

    using ValueFn = int (*)(void*);
    ValueFn fa = (ValueFn)(*(void***)&a)[0];
    ValueFn fb = (ValueFn)(*(void***)&b)[0];
    CHECK(fa(&a) == sentinel_result); // a dispatches through hook
    CHECK(fb(&b) != sentinel_result); // b dispatches through original

    pa.revert();
    CHECK_FALSE(pa.is_active());
    // Both objects restored to original shared vtable.
    CHECK(*(void***)&a == orig_vptr);
    CHECK(*(void***)&b == orig_vptr);
}

// Patching two different objects of the same class simultaneously must work.
TEST_CASE("patch_instance_vtable two objects patched simultaneously are independent") {
    Base a, b;
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Assign) - vptr set by the C++ runtime
    void* orig_vptr = *(void***)&a;

    struct Hooks {
        static int hook_a(void*) { return 111; }
        static int hook_b(void*) { return 222; }
    };

    hp::AgentContext ctx("test-ivtable-two-simultaneous");
    auto& pa = ctx.patch_instance_vtable(&a, 0, (void*)Hooks::hook_a, 4);
    auto& pb = ctx.patch_instance_vtable(&b, 0, (void*)Hooks::hook_b, 4);
    REQUIRE(ctx.ok());
    REQUIRE(pa.is_active());
    REQUIRE(pb.is_active());

    // a and b have separate vtable copies pointing to separate hooks.
    CHECK(*(void***)&a != *(void***)&b);
    CHECK(*(void***)&a != orig_vptr);
    CHECK(*(void***)&b != orig_vptr);

    using ValueFn = int (*)(void*);
    CHECK(((ValueFn)(*(void***)&a)[0])(&a) == 111);
    CHECK(((ValueFn)(*(void***)&b)[0])(&b) == 222);

    pa.revert();
    CHECK_FALSE(pa.is_active());
    CHECK(*(void***)&a == orig_vptr);
    CHECK(*(void***)&b != orig_vptr); // b still patched

    pb.revert();
    CHECK_FALSE(pb.is_active());
    CHECK(*(void***)&b == orig_vptr);
}

// InstanceVtablePatch staged API: apply() no-arg correctly re-applies
// after revert when the patch was set up via prepare/patch_slot/commit.
TEST_CASE("InstanceVtablePatch staged API apply-no-arg after revert re-activates") {
    Base obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_ptr = (*(void***)((char*)&obj))[0];

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    REQUIRE(p.patch_slot(0, (void*)my_value_hook));
    p.commit(&obj);
    REQUIRE(p.is_active());

    using ValueFn = int (*)(void*);
    CHECK(((ValueFn)(*(void***)&obj)[0])(&obj) == sentinel_result);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK((*(void***)((char*)&obj))[0] == orig_ptr);

    // Re-apply via no-arg apply() — reuses existing fake_vtable.
    REQUIRE(p.apply());
    CHECK(p.is_active());
    CHECK(((ValueFn)(*(void***)&obj)[0])(&obj) == sentinel_result);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK((*(void***)((char*)&obj))[0] == orig_ptr);
}

// Patch using VtableSlot descriptor (find_vtable_slot path).
TEST_CASE("patch_vtable using VtableSlot descriptor dispatches correctly") {
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.create != nullptr);
    REQUIRE(fixture.destroy != nullptr);
    REQUIRE(fixture.value != nullptr);
    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    void* obj = fixture.create();
    REQUIRE(obj != nullptr);
    REQUIRE(fixture.value(obj) == 11);

    using PatchFn = int (*)(void*);
    hp::VtableSlot slot{fixture.lookup_key.c_str(), "__ZTV13HPFixtureBase",
                        "__ZN13HPFixtureBase5valueEv", "HPFixtureBase::value()"};

    hp::AgentContext ctx("test-vtable-slot-descriptor");
    auto& p =
        ctx.patch_vtable<PatchFn>(slot.lib, slot.vtable_sym, slot.method_sym, fixture_vtable_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.orig != nullptr);

    CHECK(fixture.value(obj) == 1234);
    // orig must return the real original value.
    CHECK(p.orig(obj) == 11);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(fixture.value(obj) == 11);

    fixture.destroy(obj);
}

// ─── VtableSlotCandidates ────────────────────────────────────────────────────

TEST_CASE("VtableSlotCandidates: first candidate matches") {
    // Build a synthetic vtable array and a VtableSlotCandidates that uses
    // scan_vtable_base directly via find_vtable_slot.  Since find_vtable_slot
    // requires real loaded symbols, we test via the fixture library here.
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    hp::VtableSlotCandidates<2> c{
        fixture.lookup_key.c_str(),
        "HPFixtureBase::value()",
        {
            {"__ZTV13HPFixtureBase", "__ZN13HPFixtureBase5valueEv"}, // correct
            {"__ZTV13HPFixtureBase", "__hp_no_such_method_xyz"},     // wrong
        }};
    int slot = hp::find_vtable_slot(c);
    CHECK(slot >= 0);
}

TEST_CASE("VtableSlotCandidates: second candidate matches when first fails") {
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    hp::VtableSlotCandidates<2> c{
        fixture.lookup_key.c_str(),
        "HPFixtureBase::value()",
        {
            {"__ZTV13HPFixtureBase", "__hp_no_such_method_xyz"},     // fails
            {"__ZTV13HPFixtureBase", "__ZN13HPFixtureBase5valueEv"}, // correct
        }};
    int slot = hp::find_vtable_slot(c);
    CHECK(slot >= 0);
}

TEST_CASE("VtableSlotCandidates: no candidate matches returns -1") {
    hp::VtableSlotCandidates<2> c{"no_such_lib_xyz",
                                  "Ghost::method()",
                                  {
                                      {"__ZTV5Ghost", "__ZN5Ghost6methodEv"},
                                      {"__ZTV6Ghost2", "__ZN6Ghost26methodEv"},
                                  }};
    CHECK(hp::find_vtable_slot(c) == -1);
}

TEST_CASE("patch_vtable via VtableSlotCandidates dispatches correctly") {
    using PatchFn = int (*)(void*);
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.create != nullptr);
    REQUIRE(fixture.destroy != nullptr);
    REQUIRE(fixture.value != nullptr);
    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    // First candidate has a non-existent method; second is the real one.
    hp::VtableSlotCandidates<2> c{fixture.lookup_key.c_str(),
                                  "HPFixtureBase::value()",
                                  {
                                      {"__ZTV13HPFixtureBase", "__hp_no_such_method_xyz"},
                                      {"__ZTV13HPFixtureBase", "__ZN13HPFixtureBase5valueEv"},
                                  }};

    void* obj = fixture.create();
    REQUIRE(obj != nullptr);
    REQUIRE(fixture.value(obj) == 11);

    hp::AgentContext ctx("test-vtable-candidates-dispatch");
    auto& p = ctx.patch_vtable<PatchFn>(c, fixture_vtable_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.orig != nullptr);

    CHECK(fixture.value(obj) == 1234);
    CHECK(p.orig(obj) == 11);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(fixture.value(obj) == 11);

    fixture.destroy(obj);
}

TEST_CASE("InstanceVtablePatch::apply via VtableSlotCandidates") {
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.create != nullptr);
    REQUIRE(fixture.destroy != nullptr);
    REQUIRE(fixture.value != nullptr);
    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    hp::VtableSlotCandidates<2> c{fixture.lookup_key.c_str(),
                                  "HPFixtureBase::value()",
                                  {
                                      {"__ZTV13HPFixtureBase", "__hp_no_such_method_xyz"},
                                      {"__ZTV13HPFixtureBase", "__ZN13HPFixtureBase5valueEv"},
                                  }};

    void* obj = fixture.create();
    REQUIRE(obj != nullptr);
    REQUIRE(fixture.value(obj) == 11);

    hp::InstanceVtablePatch p;
    int n = hp::vtable_nslots(fixture.lookup_key.c_str(), "__ZTV13HPFixtureBase");
    REQUIRE(n > 0);
    REQUIRE(p.apply(obj, c, (void*)fixture_vtable_hook, n));
    CHECK(p.is_active());
    CHECK(fixture.value(obj) == 1234);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(fixture.value(obj) == 11);

    fixture.destroy(obj);
}

// ─── vtable_nslots ───────────────────────────────────────────────────────────

TEST_CASE("vtable_nslots on fixture library returns positive count") {
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    int n = hp::vtable_nslots(fixture.lookup_key.c_str(), "__ZTV13HPFixtureBase");
    // HPFixtureBase has at least 1 virtual method + 2 destructor slots = 3
    CHECK(n >= 3);
    CHECK(n <= 512);
}

TEST_CASE("vtable_nslots with unknown lib returns -1") {
    CHECK(hp::vtable_nslots("no_such_lib_xyz", "__ZTV13HPFixtureBase") == -1);
}

TEST_CASE("vtable_nslots with unknown symbol returns -1") {
    VtableFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    fixture.lookup_key = resolve_vtable_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());

    CHECK(hp::vtable_nslots(fixture.lookup_key.c_str(), "__hp_no_such_vtable_sym") == -1);
}

// ─── demangle ────────────────────────────────────────────────────────────────

TEST_CASE("demangle: Itanium symbol demangled correctly") {
    std::string result = hp::demangle("__ZN13HPFixtureBase5valueEv");
    // Result should contain the class and method name in readable form
    CHECK(result.find("HPFixtureBase") != std::string::npos);
    CHECK(result.find("value") != std::string::npos);
}

TEST_CASE("demangle: non-mangled symbol returned unchanged") {
    std::string sym = "printf";
    CHECK(hp::demangle(sym.c_str()) == sym);
}

TEST_CASE("demangle: null input returns empty string") {
    CHECK(hp::demangle(nullptr).empty());
}

TEST_CASE("demangle: empty string returned unchanged") {
    CHECK(hp::demangle("") == "");
}

// ─────────────────────────────────────────────────────────────────────────────
// HP_SLOT / SlotSpec tests
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("HP_SLOT produces correct SlotSpec fields") {
    auto s = HP_SLOT(VM_G1CollectForAllocation, doit);
    CHECK(strcmp(s.lib, "libjvm") == 0);
    CHECK(strcmp(s.class_name, "VM_G1CollectForAllocation") == 0);
    CHECK(strcmp(s.method_name, "doit") == 0);
    CHECK(s.arg_types == nullptr);
}

TEST_CASE("HP_SLOT_ARGS captures arg types as string") {
    auto s = HP_SLOT_ARGS(G1CollectedHeap, collect, GCCause::Cause);
    CHECK(strcmp(s.lib, "libjvm") == 0);
    CHECK(strcmp(s.class_name, "G1CollectedHeap") == 0);
    CHECK(strcmp(s.method_name, "collect") == 0);
    REQUIRE(s.arg_types != nullptr);
    CHECK(strstr(s.arg_types, "GCCause") != nullptr);
}

TEST_CASE("HP_SLOT_IN uses custom lib") {
    auto s = HP_SLOT_IN("libSystem", VM_G1CollectForAllocation, doit);
    CHECK(strcmp(s.lib, "libSystem") == 0);
}

TEST_CASE("make_vtable_sym builds correct mangled name") {
    CHECK(hp::make_vtable_sym("VM_G1CollectForAllocation") == "__ZTV25VM_G1CollectForAllocation");
    CHECK(hp::make_vtable_sym("G1CollectedHeap") == "__ZTV15G1CollectedHeap");
    CHECK(hp::make_vtable_sym("Foo") == "__ZTV3Foo");
}

TEST_CASE("make_vtable_sym: null returns empty") {
    CHECK(hp::make_vtable_sym(nullptr).empty());
}

TEST_CASE("find_vtable_slot(SlotSpec): returns -1 when lib not loaded") {
    // libjvm is not loaded in the standalone test binary
    CHECK(hp::find_vtable_slot(HP_SLOT(VM_G1CollectForAllocation, doit)) < 0);
}

TEST_CASE("find_vtable_slot(SlotSpec): null fields return -1") {
    hp::SlotSpec bad1{nullptr, "Foo", "bar", nullptr};
    hp::SlotSpec bad2{"libjvm", nullptr, "bar", nullptr};
    hp::SlotSpec bad3{"libjvm", "Foo", nullptr, nullptr};
    CHECK(hp::find_vtable_slot(bad1) < 0);
    CHECK(hp::find_vtable_slot(bad2) < 0);
    CHECK(hp::find_vtable_slot(bad3) < 0);
}

TEST_CASE("InstanceVtablePatch::prepare(obj, SlotSpec): fails with unknown lib") {
    struct Tiny {
        virtual void f() {}
        virtual ~Tiny() {}
    };
    Tiny obj;
    hp::InstanceVtablePatch p;
    CHECK_FALSE(p.prepare(&obj, HP_SLOT_IN("no_such_lib_xyz", Tiny, f)));
}

TEST_CASE("InstanceVtablePatch::patch_slot(SlotSpec): fails gracefully without libjvm") {
    struct Tiny {
        virtual void f() {}
        virtual ~Tiny() {}
    };
    static Tiny obj;
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 3));
    struct H {
        static void hook(void*) {}
    };
    CHECK_FALSE(p.patch_slot(HP_SLOT(Tiny, f), (void*)H::hook));
    p.revert();
}

TEST_CASE("AgentContext::patch_vtable(SlotSpec): fails gracefully without libjvm") {
    struct H {
        static void hook(void*) {}
    };
    typedef void (*fn_t)(void*);
    hp::AgentContext ctx("test-slotspec-ctx");
    ctx.patch_vtable(HP_SLOT(VM_G1CollectForAllocation, doit), (fn_t)H::hook);
    CHECK_FALSE(ctx.ok());
}

// ─────────────────────────────────────────────────────────────────────────────
// HP_FN / FnSpec tests
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("HP_FN produces correct FnSpec fields") {
    auto s = HP_FN(JfrChunkWriter, close);
    CHECK(strcmp(s.class_name, "JfrChunkWriter") == 0);
    CHECK(strcmp(s.method_name, "close") == 0);
    CHECK(strcmp(s.lib, "libjvm") == 0);
    CHECK(s.arg_types == nullptr);
}

TEST_CASE("HP_FN_ARGS pins an argument anchor") {
    auto s = HP_FN_ARGS(Method, set_not_compilable, char const*, int, bool);
    CHECK(strcmp(s.class_name, "Method") == 0);
    CHECK(strcmp(s.method_name, "set_not_compilable") == 0);
    CHECK(strcmp(s.arg_types, "char const*, int, bool") == 0);
}

TEST_CASE("HP_FN_IN uses custom lib") {
    auto s = HP_FN_IN("libSystem", JfrChunkWriter, close);
    CHECK(strcmp(s.lib, "libSystem") == 0);
    CHECK(strcmp(s.class_name, "JfrChunkWriter") == 0);
    CHECK(strcmp(s.method_name, "close") == 0);
    CHECK(s.arg_types == nullptr);
}

TEST_CASE("HP_FN_IN_ARGS uses custom lib plus argument anchor") {
    auto s = HP_FN_IN_ARGS("libSystem", LogFileStreamOutput, write, LogDecorations);
    CHECK(strcmp(s.lib, "libSystem") == 0);
    CHECK(strcmp(s.class_name, "LogFileStreamOutput") == 0);
    CHECK(strcmp(s.method_name, "write") == 0);
    CHECK(strcmp(s.arg_types, "LogDecorations") == 0);
}

TEST_CASE("find_fn_by_demangled: returns nullptr when libjvm not loaded") {
    CHECK(hp::find_fn_by_demangled(HP_FN(JfrChunkWriter, close)) == nullptr);
}

TEST_CASE("AgentContext::patch_inline(FnSpec): fails gracefully when lib absent") {
    struct H {
        static void hook(void*) {}
    };
    typedef void (*close_fn)(void*);
    hp::AgentContext ctx("test-fnspec-ctx");
    ctx.patch_inline(HP_FN(JfrChunkWriter, close), (close_fn)H::hook);
    CHECK_FALSE(ctx.ok());
}

#endif // !HOTPATCH_TEST_AGENT
