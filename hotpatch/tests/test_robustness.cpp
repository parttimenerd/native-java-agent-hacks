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
TEST_CASE("find_symbol both args null: no crash") {
    CHECK(hp::find_symbol(nullptr, nullptr) == nullptr);
}
TEST_CASE("scan_vtable_base null base: -1, no crash") {
    CHECK(hp::scan_vtable_base(nullptr, (void*)1, 16, "rob") == -1);
}
TEST_CASE("scan_vtable_base null target: -1, no crash") {
    void* arr[4] = {(void*)1,(void*)2,(void*)3,(void*)4};
    CHECK(hp::scan_vtable_base(arr, nullptr, 4, "rob") == -1);
}
TEST_CASE("scan_vtable_base both null: -1, no crash") {
    CHECK(hp::scan_vtable_base(nullptr, nullptr, 16, "rob") == -1);
}
TEST_CASE("scan_vtable_base max_scan negative: -1, no crash") {
    void* arr[4] = {(void*)1,(void*)2,(void*)3,(void*)4};
    CHECK(hp::scan_vtable_base(arr, (void*)1, -1, "rob") == -1);
}
TEST_CASE("make_writable null: returns false, no crash") {
    CHECK_FALSE(hp::make_writable(nullptr, 64));
}
TEST_CASE("make_text_writable null: returns false, no crash") {
    CHECK_FALSE(hp::make_text_writable(nullptr, 64));
}
TEST_CASE("restore_protection null: returns false, no crash") {
#ifdef __APPLE__
    CHECK_FALSE(hp::restore_protection(nullptr, 64, VM_PROT_READ | VM_PROT_WRITE));
#else
    CHECK_FALSE(hp::restore_protection(nullptr, 64, PROT_READ | PROT_WRITE));
#endif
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

static int rob_hook_42(void*) { return 42; }
static int rob_hook_99(void*) { return 99; }

struct RegistrySnapshot {
    hp::detail::PatchRegistry& r;
    hp::detail::PatchRecord entries[hp::detail::kMaxRegistry];
    int count;

    RegistrySnapshot() : r(hp::detail::g_registry()), count(0) {
        std::lock_guard<std::mutex> guard(r.lock);
        count = r.count;
        for (int i = 0; i < count; i++) entries[i] = r.entries[i];
    }

    ~RegistrySnapshot() {
        std::lock_guard<std::mutex> guard(r.lock);
        r.count = count;
        for (int i = 0; i < count; i++) r.entries[i] = entries[i];
    }
};

TEST_CASE("AgentContext 64 patches apply and revert cleanly") {
    struct Tiny { virtual void f(){} virtual ~Tiny(){} };
    static Tiny arr[64];
    struct H { static void fn(void*) {} };
    hp::AgentContext ctx("test-rob-64");
    for (int i = 0; i < 64; i++)
        ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 4);
    CHECK(true);  // ~AgentContext reverts all — no crash = pass
}

TEST_CASE("InstanceVtablePatch: 1000 apply/revert cycles same object, no corruption") {
    struct Tiny { virtual int v() { return 1; } virtual ~Tiny(){} };
    Tiny obj;
    void* orig = (*(void***)((char*)&obj))[0];
    for (int i = 0; i < 1000; i++) {
        hp::InstanceVtablePatch p;
        REQUIRE(p.prepare(&obj, 4));
        REQUIRE(p.patch_slot(0, (void*)rob_hook_42));
        p.commit(&obj);
        CHECK(p.is_active());
        p.revert();
        CHECK_FALSE(p.is_active());
        // vtable must be restored each time
        CHECK((*(void***)((char*)&obj))[0] == orig);
    }
}

TEST_CASE("InstanceVtablePatch double-revert same patch is safe") {
    struct Tiny { virtual int v() { return 7; } virtual ~Tiny(){} };
    Tiny obj;
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 4));
    REQUIRE(p.patch_slot(0, (void*)rob_hook_99));
    p.commit(&obj);
    p.revert();
    p.revert();  // second revert on already-reverted patch — must not crash
    CHECK_FALSE(p.is_active());
}

TEST_CASE("InlinePatch default-constructed: not active, no crash on revert") {
    hp::InlinePatch<void(*)()> p;
    CHECK_FALSE(p.is_active());
    p.revert();
    CHECK_FALSE(p.is_active());
}

TEST_CASE("VtablePatch default-constructed: not active, no crash on revert/apply") {
    hp::VtablePatch<void(*)()> p;
    CHECK_FALSE(p.is_active());
    p.revert();
    CHECK_FALSE(p.apply());  // apply() with no saved state returns false
    CHECK_FALSE(p.is_active());
}

TEST_CASE("VtablePatch apply after revert reactivates registry entry") {
    void* mem = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(mem != MAP_FAILED);
    void** slots = (void**)mem;
    slots[0] = (void*)0x1111;
    hp::VtablePatch<void(*)()> p;
    p.orig = (void(*)())slots[0];
    p.repl_ = (void(*)())0x2222;
    p.slot_ptr = &slots[0];
    p.slot_ptr_saved_ = &slots[0];

    hp::detail::registry_add(hp::detail::PatchType::Vtable, "test-vtable", &slots[0], (void*)p.orig, (void*)p.repl_);
    p.revert();

    {
        hp::detail::PatchRegistry& r = hp::detail::g_registry();
        std::lock_guard<std::mutex> guard(r.lock);
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == &slots[0]) {
                found = true;
                CHECK_FALSE(r.entries[i].active);
                break;
            }
        }
        REQUIRE(found);
    }

    REQUIRE(p.apply());
    CHECK(p.is_active());
    CHECK(slots[0] == (void*)p.repl_);

    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    std::lock_guard<std::mutex> guard(r.lock);
    bool found = false;
    for (int i = 0; i < r.count; i++) {
        if (r.entries[i].slot_ptr == &slots[0]) {
            found = true;
            CHECK(r.entries[i].active);
            break;
        }
    }
    REQUIRE(found);

    munmap(mem, 4096);
}

TEST_CASE("patch registry add with same slot_ptr updates in place without growing count") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    void* slot = (void*)0xABC0;
    int idx = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        if (r.count == 0) {
            r.count = 1;
            idx = 0;
        } else {
            idx = r.count - 1;
        }
        r.entries[idx] = { hp::detail::PatchType::Vtable, true, "first", slot, (void*)0x1111, (void*)0x2222 };
    }

    hp::detail::registry_add(hp::detail::PatchType::Inline, "second", slot, (void*)0x3333, (void*)0x4444);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == (snapshot.count == 0 ? 1 : snapshot.count));
        CHECK(r.entries[idx].type == hp::detail::PatchType::Inline);
        CHECK(r.entries[idx].slot_ptr == slot);
        CHECK(r.entries[idx].orig_addr == (void*)0x3333);
        CHECK(r.entries[idx].repl_addr == (void*)0x4444);
        CHECK(r.entries[idx].active);
    }
}

TEST_CASE("patch registry reuses inactive entry for new slot_ptr without growing count") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    int seeded_idx = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        if (r.count == 0) {
            r.count = 1;
            seeded_idx = 0;
        } else {
            seeded_idx = r.count - 1;
        }
        r.entries[seeded_idx] = { hp::detail::PatchType::Vtable, false, "inactive", (void*)0xAAA0, (void*)0x1111, (void*)0x2222 };
    }

    hp::detail::registry_add(hp::detail::PatchType::Instance, "replacement", (void*)0xBBB0,
                             (void*)0x3333, (void*)0x4444);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == (snapshot.count == 0 ? 1 : snapshot.count));
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void*)0xBBB0) {
                found = true;
                CHECK(r.entries[i].type == hp::detail::PatchType::Instance);
                CHECK(r.entries[i].orig_addr == (void*)0x3333);
                CHECK(r.entries[i].repl_addr == (void*)0x4444);
                CHECK(r.entries[i].active);
                break;
            }
        }
        CHECK(found);
        bool seeded_slot_unchanged_or_reused =
            r.entries[seeded_idx].slot_ptr == (void*)0xAAA0 ||
            r.entries[seeded_idx].slot_ptr == (void*)0xBBB0;
        CHECK(seeded_slot_unchanged_or_reused);
    }
}

TEST_CASE("InstanceVtablePatch default-constructed: not active, no crash on revert/apply") {
    hp::InstanceVtablePatch p;
    CHECK_FALSE(p.is_active());
    p.revert();
    CHECK_FALSE(p.apply());  // no saved state → false
    CHECK_FALSE(p.is_active());
}

TEST_CASE("InstanceVtablePatch apply after revert reactivates registry entry") {
    struct Tiny { virtual int v() { return 1; } virtual ~Tiny() {} };
    Tiny obj;

    hp::AgentContext ctx("test-instance-registry-reactivation");
    auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)rob_hook_42, 4);
    REQUIRE(ctx.ok());

    void*** slot_key = (void***)&obj;
    p.revert();

    {
        hp::detail::PatchRegistry& r = hp::detail::g_registry();
        std::lock_guard<std::mutex> guard(r.lock);
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_key) {
                found = true;
                CHECK_FALSE(r.entries[i].active);
                break;
            }
        }
        REQUIRE(found);
    }

    REQUIRE(p.apply());
    CHECK(p.is_active());

    {
        hp::detail::PatchRegistry& r = hp::detail::g_registry();
        std::lock_guard<std::mutex> guard(r.lock);
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_key) {
                found = true;
                CHECK(r.entries[i].active);
                break;
            }
        }
        REQUIRE(found);
    }
}

#endif // !HOTPATCH_TEST_AGENT
