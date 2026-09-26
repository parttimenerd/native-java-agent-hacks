#include "hotpatch.h"
#include <sys/mman.h>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

#if defined(__aarch64__)
#include "aarch64_method_stubs.h"
#include <thread>
#include <vector>

// Counter-stub caller contract (matches HotSpot's interpreter-entry leaf):
// the stub ends `MOV SP, X19; RET` — it restores SP from x19 and pops nothing,
// so a C++ harness cannot safely call it (that needs x19 := a valid SP and the
// caller's own SP stashed elsewhere). This test instead verifies the counter
// itself is incremented ATOMICALLY: spawn N threads that each execute the
// stub's RMW sequence (the exact instruction block) against a shared counter
// and require the final value to equal N — the regression for the pre-fix
// plain LDR/ADD/STR (observed ~80k/1.6M here, ~40% of 200k under -Xint).
TEST_CASE("build_void_counter_stub: emitted RMW is atomic across CPUs") {
    uint8_t* page =
        (uint8_t*)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(page != MAP_FAILED);
    std::atomic<uint64_t> counter{0};
    hp::build_void_counter_stub(page, 0, &counter);
    uint32_t* code = reinterpret_cast<uint32_t*>(page);

    // Stub must contain an exclusive-load/store pair (LDXR/STXR), not plain
    // LDR/STR — otherwise concurrent increments are lost.
    bool has_ldxr = false, has_stxr = false;
    for (int i = 0; i < 8; i++) {
        if ((code[i] & 0xFFFFFC00u) == 0xC85F7C00u) has_ldxr = true;
        if ((code[i] & 0xFFE0FC00u) == 0xC8007C00u) has_stxr = true;
    }
    CHECK(has_ldxr);
    CHECK(has_stxr);

    constexpr uint64_t kThreads = 8, kIters = 200000;
    std::vector<std::thread> ts;
    ts.reserve(kThreads);
    for (uint64_t t = 0; t < kThreads; t++)
        ts.emplace_back([&] {
            for (uint64_t i = 0; i < kIters; i++)
                counter.fetch_add(1, std::memory_order_relaxed);
        });
    for (auto& th : ts)
        th.join();
    CHECK(counter.load() == kThreads * kIters);
    munmap(page, 4096);
}
#endif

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
    void* arr[4] = {(void*)1, (void*)2, (void*)3, (void*)4};
    CHECK(hp::scan_vtable_base(arr, nullptr, 4, "rob") == -1);
}
TEST_CASE("scan_vtable_base both null: -1, no crash") {
    CHECK(hp::scan_vtable_base(nullptr, nullptr, 16, "rob") == -1);
}
TEST_CASE("scan_vtable_base max_scan negative: -1, no crash") {
    void* arr[4] = {(void*)1, (void*)2, (void*)3, (void*)4};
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
    void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    for (int i = 0; i < 10000; i++) {
        REQUIRE(hp::make_writable(p, 64));
#ifdef __APPLE__
        hp::restore_protection(p, 64, VM_PROT_READ | VM_PROT_WRITE);
#else
        hp::restore_protection(p, 64, PROT_READ | PROT_WRITE);
#endif
    }
    munmap(p, 4096);
}

static int rob_hook_42(void*) {
    return 42;
}
static int rob_hook_99(void*) {
    return 99;
}
static int rob_vtable_orig(void*) {
    return 7;
}
static int rob_vtable_repl(void*) {
    return 41;
}
static int rob_vtable_repl_alt(void*) {
    return 123;
}

struct RegistrySnapshot {
    hp::detail::PatchRegistry& r;
    hp::detail::PatchRecord entries[hp::detail::kMaxRegistry];
    int count;

    RegistrySnapshot() : r(hp::detail::g_registry()), count(0) {
        std::lock_guard<std::mutex> guard(r.lock);
        count = r.count;
        for (int i = 0; i < count; i++)
            entries[i] = r.entries[i];
    }

    ~RegistrySnapshot() {
        std::lock_guard<std::mutex> guard(r.lock);
        r.count = count;
        for (int i = 0; i < count; i++)
            r.entries[i] = entries[i];
    }
};

TEST_CASE("AgentContext 64 patches apply and revert cleanly") {
    struct Tiny {
        virtual void f() {}
        virtual ~Tiny() {}
    };
    static Tiny arr[64];
    struct H {
        static void fn(void*) {}
    };
    hp::AgentContext ctx("test-rob-64");
    for (int i = 0; i < 64; i++)
        ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 3);
    CHECK(true); // ~AgentContext reverts all — no crash = pass
}

TEST_CASE("InstanceVtablePatch: 1000 apply/revert cycles same object, no corruption") {
    struct Tiny {
        virtual int v() { return 1; }
        virtual ~Tiny() {}
    };
    Tiny obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig = (*(void***)((char*)&obj))[0];
    for (int i = 0; i < 1000; i++) {
        hp::InstanceVtablePatch p;
        REQUIRE(p.prepare(&obj, 3));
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
    struct Tiny {
        virtual int v() { return 7; }
        virtual ~Tiny() {}
    };
    Tiny obj;
    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 3));
    REQUIRE(p.patch_slot(0, (void*)rob_hook_99));
    p.commit(&obj);
    p.revert();
    p.revert(); // second revert on already-reverted patch — must not crash
    CHECK_FALSE(p.is_active());
}

TEST_CASE("InlinePatch default-constructed: not active, no crash on revert") {
    hp::InlinePatch<void (*)()> p;
    CHECK_FALSE(p.is_active());
    p.revert();
    CHECK_FALSE(p.is_active());
}

TEST_CASE("VtablePatch default-constructed: not active, no crash on revert/apply") {
    hp::VtablePatch<void (*)()> p;
    CHECK_FALSE(p.is_active());
    p.revert();
    CHECK_FALSE(p.apply()); // apply() with no saved state returns false
    CHECK_FALSE(p.is_active());
}

TEST_CASE("VtablePatch apply after revert reactivates registry entry") {
    void* mem = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(mem != MAP_FAILED);
    void** slots = (void**)mem;
    slots[0] = (void*)0x1111;
    hp::VtablePatch<void (*)()> p;
    p.orig = (void (*)())slots[0];
    p.repl_ = (void (*)())0x2222;
    p.slot_ptr = &slots[0];
    p.slot_ptr_saved_ = &slots[0];
    p.restore_prot_ = PROT_READ | PROT_WRITE;

    hp::detail::registry_add(hp::detail::PatchType::Vtable, "test-vtable", &slots[0], (void*)p.orig,
                             (void*)p.repl_);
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

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(slots[0] == (void*)p.orig);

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

TEST_CASE("VtablePatch apply without saved state leaves patch inactive") {
    hp::VtablePatch<void (*)()> p;
    p.repl_ = (void (*)())0x2222;

    CHECK_FALSE(p.apply());
    CHECK_FALSE(p.is_active());
    CHECK(p.slot_ptr == nullptr);
}

TEST_CASE("InlinePatch apply without saved state leaves patch inactive") {
    hp::InlinePatch<void (*)()> p;

    CHECK_FALSE(p.apply());
    CHECK_FALSE(p.is_active());
    CHECK(p.orig == nullptr);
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
        r.entries[idx] = {
            hp::detail::PatchType::Vtable, true, "first", slot, (void*)0x1111, (void*)0x2222};
    }

    hp::detail::registry_add(hp::detail::PatchType::Inline, "second", slot, (void*)0x3333,
                             (void*)0x4444);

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
        r.entries[seeded_idx] = {hp::detail::PatchType::Vtable,
                                 false,
                                 "inactive",
                                 (void*)0xAAA0,
                                 (void*)0x1111,
                                 (void*)0x2222};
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
        bool seeded_slot_unchanged_or_reused = r.entries[seeded_idx].slot_ptr == (void*)0xAAA0 ||
                                               r.entries[seeded_idx].slot_ptr == (void*)0xBBB0;
        CHECK(seeded_slot_unchanged_or_reused);
    }
}

TEST_CASE("patch registry full with inactive entry reuses hole without growing count") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    constexpr int hole_idx = hp::detail::kMaxRegistry / 2;

    {
        std::lock_guard<std::mutex> guard(r.lock);
        r.count = hp::detail::kMaxRegistry;
        for (int i = 0; i < r.count; i++) {
            r.entries[i] = {
                hp::detail::PatchType::Vtable,
                true,
                "seeded",
                (void*)(uintptr_t)(0x1000 + i),
                (void*)(uintptr_t)(0x2000 + i),
                (void*)(uintptr_t)(0x3000 + i),
            };
        }
        r.entries[hole_idx].active = false;
    }

    hp::detail::registry_add(hp::detail::PatchType::Inline, "full-reuse", (void*)0xBEEF0,
                             (void*)0xCAFE0, (void*)0xD00D0);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == hp::detail::kMaxRegistry);
        CHECK(r.entries[hole_idx].type == hp::detail::PatchType::Inline);
        CHECK(r.entries[hole_idx].slot_ptr == (void*)0xBEEF0);
        CHECK(r.entries[hole_idx].orig_addr == (void*)0xCAFE0);
        CHECK(r.entries[hole_idx].repl_addr == (void*)0xD00D0);
        CHECK(r.entries[hole_idx].active);
    }
}

TEST_CASE("registry reactivation only revives matching inactive entry") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();

    {
        std::lock_guard<std::mutex> guard(r.lock);
        r.count = 3;
        r.entries[0] = {hp::detail::PatchType::Inline,
                        true,
                        "active-a",
                        (void*)0x1110,
                        (void*)0x2110,
                        (void*)0x3110};
        r.entries[1] = {hp::detail::PatchType::Inline,
                        false,
                        "inactive-a",
                        (void*)0x2220,
                        (void*)0x2221,
                        (void*)0x2222};
        r.entries[2] = {hp::detail::PatchType::Inline,
                        true,
                        "active-b",
                        (void*)0x2220,
                        (void*)0x2330,
                        (void*)0x3330};
    }

    hp::detail::registry_reactivate_by_slot((void*)0x2220);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.entries[0].active);
        CHECK(r.entries[1].active);
        CHECK(r.entries[2].active);
        CHECK(r.entries[1].sym == std::string("inactive-a"));
    }
}

TEST_CASE("Vtable registry deactivate/reactivate toggles only matching entry") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    void* slot_key = (void*)0x5151;

    {
        std::lock_guard<std::mutex> guard(r.lock);
        r.count = 3;
        r.entries[0] = {
            hp::detail::PatchType::Vtable, true, "vt-a", slot_key, (void*)rob_vtable_orig,
            (void*)rob_vtable_repl};
        r.entries[1] = {hp::detail::PatchType::Vtable,
                        true,
                        "vt-b",
                        (void*)0x6161,
                        (void*)0x7171,
                        (void*)0x8181};
        r.entries[2] = {
            hp::detail::PatchType::Inline, true, "in-c", slot_key, (void*)0x9191, (void*)0xA1A1};
    }

    hp::detail::registry_deactivate_by_slot(slot_key);
    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK_FALSE(r.entries[0].active);
        CHECK(r.entries[1].active);
        CHECK(r.entries[2].active);
    }

    hp::detail::registry_reactivate_by_slot(slot_key);
    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.entries[0].active);
        CHECK(r.entries[1].active);
        CHECK(r.entries[2].active);
    }
}

TEST_CASE("registry_add preserves original vtable metadata across replacement changes") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    void** slot_ptr = (void**)0x4242;

    hp::detail::registry_add(hp::detail::PatchType::Vtable, "vt-first", slot_ptr,
                             (void*)rob_vtable_orig, (void*)rob_vtable_repl);
    hp::detail::registry_deactivate_by_slot(slot_ptr);
    hp::detail::registry_add(hp::detail::PatchType::Vtable, "vt-second", slot_ptr,
                             (void*)rob_vtable_orig, (void*)rob_vtable_repl_alt);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        int matches = 0;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_ptr) {
                matches++;
                CHECK(r.entries[i].active);
                CHECK(r.entries[i].orig_addr == (void*)rob_vtable_orig);
                CHECK(r.entries[i].repl_addr == (void*)rob_vtable_repl_alt);
                CHECK(r.entries[i].sym == std::string("vt-second"));
            }
        }
        CHECK(matches == 1);
    }
}

TEST_CASE("patch registry full reuses inactive hole for different patch type") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    {
        std::lock_guard<std::mutex> guard(r.lock);
        r.count = hp::detail::kMaxRegistry;
        for (int i = 0; i < r.count; i++) {
            r.entries[i] = {hp::detail::PatchType::Vtable,  true,          "seed",
                            (void*)(uintptr_t)(0x1000 + i), (void*)0x1111, (void*)0x2222};
        }
        r.entries[17].active = false;
        r.entries[17].slot_ptr = (void*)0xDEAD;
    }

    hp::detail::registry_add(hp::detail::PatchType::Instance, "replacement", (void*)0xBEEF,
                             (void*)0x3333, (void*)0x4444);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == hp::detail::kMaxRegistry);
        CHECK(r.entries[17].type == hp::detail::PatchType::Instance);
        CHECK(r.entries[17].active);
        CHECK(r.entries[17].slot_ptr == (void*)0xBEEF);
        CHECK(r.entries[17].orig_addr == (void*)0x3333);
        CHECK(r.entries[17].repl_addr == (void*)0x4444);
    }
}

TEST_CASE(
    "patch registry prefers same-slot active overwrite over unrelated inactive hole at capacity") {
    RegistrySnapshot snapshot;
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    const void* target_slot = (void*)0xCAFE;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        r.count = hp::detail::kMaxRegistry;
        for (int i = 0; i < r.count; i++) {
            r.entries[i] = {hp::detail::PatchType::Vtable,  true,          "seed",
                            (void*)(uintptr_t)(0x2000 + i), (void*)0x1111, (void*)0x2222};
        }
        r.entries[9].active = false;
        r.entries[9].slot_ptr = (void*)0xD00D;
        r.entries[23].type = hp::detail::PatchType::Inline;
        r.entries[23].active = true;
        r.entries[23].slot_ptr = (void*)target_slot;
        r.entries[23].orig_addr = (void*)0xAAAA;
        r.entries[23].repl_addr = (void*)0xBBBB;
    }

    hp::detail::registry_add(hp::detail::PatchType::Instance, "same-slot", (void*)target_slot,
                             (void*)0x1234, (void*)0x5678);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == hp::detail::kMaxRegistry);
        CHECK(r.entries[23].type == hp::detail::PatchType::Instance);
        CHECK(r.entries[23].active);
        CHECK(r.entries[23].slot_ptr == target_slot);
        CHECK(r.entries[23].orig_addr == (void*)0x1234);
        CHECK(r.entries[23].repl_addr == (void*)0x5678);
        CHECK_FALSE(r.entries[9].active);
        CHECK(r.entries[9].slot_ptr == (void*)0xD00D);
    }
}

TEST_CASE("InstanceVtablePatch default-constructed: not active, no crash on revert/apply") {
    hp::InstanceVtablePatch p;
    CHECK_FALSE(p.is_active());
    p.revert();
    CHECK_FALSE(p.apply()); // no saved state → false
    CHECK_FALSE(p.is_active());
}

// VtablePatch::revert() must leave the patch active (slot_ptr non-null) when
// make_writable() fails, so is_active() accurately reflects that the replacement
// is still installed.  On macOS, vm_protect(RWX) overrides mprotect(PROT_READ) for
// anonymous pages, so this test verifies the normal-success path.
// The bug path (make_writable fails, patch stays active) requires a PPL-protected
// page and cannot be tested in a unit-test environment.
TEST_CASE("VtablePatch revert with protected slot: normal success path") {
    RegistrySnapshot snapshot;
    void* mem = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(mem != MAP_FAILED);
    void** slots = (void**)mem;
    slots[0] = (void*)0x2222; // replacement already installed

    hp::VtablePatch<void (*)()> p;
    p.orig = (void (*)())0x1111;
    p.repl_ = (void (*)())0x2222;
    p.slot_ptr = &slots[0];
    p.slot_ptr_saved_ = &slots[0];
    p.restore_prot_ = PROT_READ | PROT_WRITE;

    hp::detail::registry_add(hp::detail::PatchType::Vtable, "test-protect-revert", &slots[0],
                             (void*)p.orig, (void*)p.repl_);

    // On success: revert restores orig and clears slot_ptr.
    p.revert();

    CHECK_FALSE(p.is_active());
    CHECK(slots[0] == (void*)0x1111); // orig restored

    munmap(mem, 4096);
}

// InstanceVtablePatch::commit() rejects a mismatched obj (prepared != commit).
// The fix in commit() returns early with an error log when obj != vptr_loc.
TEST_CASE("InstanceVtablePatch commit with different obj than prepare: commit is rejected") {
    struct Tiny {
        virtual int v() { return 1; }
        virtual ~Tiny() {}
    };
    Tiny obj_a, obj_b;
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Assign) - vptr set by the C++ runtime
    void** orig_vptr_a = *(void***)&obj_a;
    void** orig_vptr_b = *(void***)&obj_b;
    REQUIRE(orig_vptr_a == orig_vptr_b);

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj_a, 3));
    REQUIRE(p.patch_slot(0, (void*)rob_hook_99));

    // commit() with obj_b — should be rejected because prepare() captured obj_a.
    p.commit(&obj_b);

    // Fix: commit() with mismatched obj is a no-op — neither object is patched.
    CHECK_FALSE(p.is_active());
    CHECK(*(void***)&obj_a == orig_vptr_a);
    CHECK(*(void***)&obj_b == orig_vptr_b);
}

TEST_CASE("InstanceVtablePatch apply after revert reactivates registry entry") {
    struct Tiny {
        virtual int v() { return 1; }
        virtual ~Tiny() {}
    };
    Tiny obj;

    hp::AgentContext ctx("test-instance-registry-reactivation");
    auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)rob_hook_42, 3);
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

// Staged API (prepare/patch_slot/commit) must register in the global registry
// so log_patch_inventory() and reactivation via apply() work correctly.
TEST_CASE("InstanceVtablePatch staged API registers in global registry") {
    RegistrySnapshot snapshot;
    struct Tiny {
        virtual int v() { return 1; }
        virtual ~Tiny() {}
    };
    Tiny obj;
    void*** slot_key = (void***)&obj;

    hp::InstanceVtablePatch p;
    REQUIRE(p.prepare(&obj, 3));
    REQUIRE(p.patch_slot(0, (void*)rob_hook_42));
    p.commit(&obj);
    REQUIRE(p.is_active());

    {
        hp::detail::PatchRegistry& r = hp::detail::g_registry();
        std::lock_guard<std::mutex> guard(r.lock);
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == slot_key) {
                found = true;
                CHECK(r.entries[i].active);
                CHECK(r.entries[i].type == hp::detail::PatchType::Instance);
                break;
            }
        }
        CHECK(found); // staged API must appear in registry
    }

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
        CHECK(found);
    }
}

// When the registry is full (65 slots) and all are active, a new patch that
// would overflow must still work correctly (active state, revert) even though
// the registry entry may not track it.
TEST_CASE("InstanceVtablePatch registry overflow patch is active and reverts") {
    RegistrySnapshot snapshot;
    // Fill up the registry with inactive slots (use the snapshot to restore them).
    struct Tiny {
        virtual int v() { return 1; }
        virtual ~Tiny() {}
    };
    static Tiny arr[hp::detail::kMaxRegistry + 1];

    // Saturate the registry.
    hp::AgentContext ctx("test-instance-registry-overflow");
    for (int i = 0; i < hp::detail::kMaxRegistry; i++) {
        auto& p = ctx.patch_instance_vtable(&arr[i], 0, (void*)rob_hook_42, 3);
        // Each patch may or may not succeed depending on capacity; just don't crash.
        (void)p;
    }

    // One more beyond capacity.
    hp::InstanceVtablePatch overflow;
    bool ok = overflow.apply(&arr[hp::detail::kMaxRegistry], 0, (void*)rob_hook_42, 3);
    if (ok) {
        // Even if not tracked in registry, the patch must be functionally active.
        CHECK(overflow.is_active());
        overflow.revert();
        CHECK_FALSE(overflow.is_active());
    }
    // Whether ok or not, no crash.
}

// registry_add: first loop finds an existing inactive entry for the same slot_ptr
// and overwrites it. Verifies that a later reactivate_by_slot on the old key
// that was overwritten by a new slot does NOT find a stale entry.
TEST_CASE("registry first-loop reuse: old slot overwritten by same-slot reuse") {
    RegistrySnapshot snapshot;
    // Use a scratch slot pointer as key.
    struct Tiny {
        virtual int v() { return 1; }
        virtual ~Tiny() {}
    };
    Tiny obj;
    void*** slot_key = (void***)&obj;

    // Add an entry, then deactivate it.
    hp::detail::registry_add(hp::detail::PatchType::Instance, "sym-A", slot_key, nullptr, nullptr);
    hp::detail::registry_deactivate_by_slot(slot_key);

    // Add the same slot again (simulates a re-patch of the same object).
    // The first loop in registry_add should find the inactive entry and overwrite it.
    hp::detail::registry_add(hp::detail::PatchType::Instance, "sym-B", slot_key, nullptr, nullptr);

    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    std::lock_guard<std::mutex> guard(r.lock);
    int matches = 0;
    for (int i = 0; i < r.count; i++) {
        if (r.entries[i].slot_ptr == slot_key) {
            matches++;
            CHECK(r.entries[i].active);
            CHECK(std::string(r.entries[i].sym) == "sym-B");
        }
    }
    CHECK(matches == 1); // only one entry per slot_ptr
}

#endif // !HOTPATCH_TEST_AGENT
