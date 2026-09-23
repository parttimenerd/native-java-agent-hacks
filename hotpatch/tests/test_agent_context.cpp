#include "hotpatch.h"
#include <cstring>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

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

struct Greet {
    virtual int hello() { return 1; }
    virtual ~Greet() {}
};
struct GreetChild : Greet {
    int hello() override { return 2; }
};
static int hook_hello(void* /*self*/) {
    return 99;
}
static int inline_fail_hook() {
    return -1;
}

TEST_CASE("AgentContext default-constructed: ok() true, error empty") {
    hp::AgentContext ctx("test-ctx-empty");
    CHECK(ctx.ok());
    CHECK(ctx.error_message().empty());
}

TEST_CASE("AgentContext failing patch: ok() false, error_message non-empty") {
    hp::AgentContext ctx("test-ctx-fail");
    using IntFn = int (*)();
    auto& p = ctx.patch_inline<IntFn>("libc", "__hp_no_such_symbol_xyz", inline_fail_hook);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(ctx.error_message().empty());
    CHECK_FALSE(p.is_active());
}

TEST_CASE("AgentContext error_message contains the failing symbol name") {
    hp::AgentContext ctx("test-ctx-sym-in-errmsg");
    using IntFn = int (*)();
    ctx.patch_inline<IntFn>("libc", "__hp_sym_in_errmsg_xyz", inline_fail_hook);
    CHECK_FALSE(ctx.ok());
    std::string_view msg = ctx.error_message();
    CHECK(msg.find("__hp_sym_in_errmsg_xyz") != std::string_view::npos);
}

TEST_CASE("AgentContext first failure remains sticky after later successful patch reapply") {
    GreetChild obj; // must outlive ctx so revert() can write back the vtable ptr
    hp::AgentContext ctx("test-ctx-sticky-reapply");
    using IntFn = int (*)();

    ctx.patch_inline<IntFn>("libc", "__hp_sticky_first_failure_xyz", inline_fail_hook);
    REQUIRE_FALSE(ctx.ok());
    const std::string first_error(ctx.error_message());
    REQUIRE(first_error.find("__hp_sticky_first_failure_xyz") != std::string::npos);

    auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
    REQUIRE(good.is_active());
    good.revert();
    CHECK_FALSE(good.is_active());
    REQUIRE(good.apply());
    CHECK(good.is_active());

    CHECK_FALSE(ctx.ok());
    CHECK(ctx.error_message() == first_error);
}

TEST_CASE("AgentContext success-only context keeps empty error_message across revert and reapply") {
    GreetChild obj; // must outlive ctx so revert() can write back the vtable ptr
    hp::AgentContext ctx("test-ctx-success-empty-error");

    auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
    REQUIRE(good.is_active());
    CHECK(ctx.ok());
    CHECK(ctx.error_message().empty());

    good.revert();
    CHECK_FALSE(good.is_active());
    CHECK(ctx.ok());
    CHECK(ctx.error_message().empty());

    REQUIRE(good.apply());
    CHECK(good.is_active());
    CHECK(ctx.ok());
    CHECK(ctx.error_message().empty());
}

TEST_CASE("AgentContext all patches attempted even after failure") {
    hp::AgentContext ctx("test-ctx-all");
    using IntFn = int (*)();
    auto& p1 = ctx.patch_inline<IntFn>("libc", "__hp_bad1", inline_fail_hook);
    auto& p2 = ctx.patch_inline<IntFn>("libc", "__hp_bad2", inline_fail_hook);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p1.is_active());
    CHECK_FALSE(p2.is_active());
    CHECK(!ctx.error_message().empty());
}

TEST_CASE("AgentContext mix of passing and failing patches") {
    GreetChild obj; // must outlive ctx
    hp::AgentContext ctx("test-ctx-mix");
    using IntFn = int (*)();
    auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
    auto& bad = ctx.patch_inline<IntFn>("libc", "__hp_nonexistent", inline_fail_hook);
    CHECK_FALSE(ctx.ok());
    CHECK(good.is_active());
    CHECK_FALSE(bad.is_active());
}

TEST_CASE("AgentContext destructor reverts active patches") {
    GreetChild obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_fn = (*(void***)((char*)&obj))[0];
    {
        hp::AgentContext ctx("test-ctx-dtor");
        auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
        CHECK(p.is_active());
    }
    void* after_fn = (*(void***)((char*)&obj))[0];
    CHECK(after_fn == orig_fn);
}

TEST_CASE("Two sequential AgentContext objects do not interfere") {
    GreetChild obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_fn = (*(void***)((char*)&obj))[0];
    {
        hp::AgentContext ctx1("test-ctx-seq1");
        ctx1.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
    }
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);
    {
        hp::AgentContext ctx2("test-ctx-seq2");
        ctx2.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
        CHECK(ctx2.ok());
    }
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);
}

TEST_CASE("AgentContext revert_all is idempotent (callable multiple times)") {
    GreetChild obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_fn = (*(void***)((char*)&obj))[0];
    hp::AgentContext ctx("test-ctx-revertall");
    ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
    ctx.revert_all();
    ctx.revert_all(); // second call must not crash
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);
}

TEST_CASE("AgentContext error_message on second (ignored) failure stays at first symbol") {
    hp::AgentContext ctx("test-ctx-first-err");
    using IntFn = int (*)();
    ctx.patch_inline<IntFn>("libc", "__hp_first_bad_sym", inline_fail_hook);
    ctx.patch_inline<IntFn>("libc", "__hp_second_bad_sym", inline_fail_hook);
    // error_message should name the *first* failing symbol
    CHECK(ctx.error_message().find("__hp_first_bad_sym") != std::string_view::npos);
}

TEST_CASE("AgentContext with successful patch then failed patch: ok() false") {
    GreetChild obj;
    hp::AgentContext ctx("test-ctx-ok-then-fail");
    using IntFn = int (*)();
    auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
    ctx.patch_inline<IntFn>("libc", "__hp_bad_after_good", inline_fail_hook);
    CHECK_FALSE(ctx.ok());
    CHECK(good.is_active());
}

TEST_CASE("AgentContext mixed patch types across repeated teardown reuse keep inventory stable") {
    RegistrySnapshot snapshot;
    GreetChild obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_fn = (*(void***)((char*)&obj))[0];
    hp::detail::PatchRegistry& r = hp::detail::g_registry();

    {
        hp::AgentContext ctx1("test-ctx-mixed-reuse-1");
        using IntFn = int (*)();
        auto& good = ctx1.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
        auto& bad = ctx1.patch_inline<IntFn>("libc", "__hp_ctx_mixed_reuse_bad1", inline_fail_hook);
        CHECK(good.is_active());
        CHECK_FALSE(bad.is_active());
        CHECK_FALSE(ctx1.ok());
    }
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);

    int count_after_first = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        count_after_first = r.count;
        bool found_instance = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void***)&obj) {
                found_instance = true;
                CHECK_FALSE(r.entries[i].active);
            }
        }
        CHECK(found_instance);
    }

    {
        hp::AgentContext ctx2("test-ctx-mixed-reuse-2");
        using IntFn = int (*)();
        auto& good = ctx2.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
        auto& bad = ctx2.patch_inline<IntFn>("libc", "__hp_ctx_mixed_reuse_bad2", inline_fail_hook);
        CHECK(good.is_active());
        CHECK_FALSE(bad.is_active());
        CHECK_FALSE(ctx2.ok());
    }
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == count_after_first);
        bool found_instance = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void***)&obj) {
                found_instance = true;
                CHECK_FALSE(r.entries[i].active);
            }
        }
        CHECK(found_instance);
    }
}

TEST_CASE("AgentContext revert_all then destructor does not drift mixed inventory") {
    RegistrySnapshot snapshot;
    GreetChild obj;
    // NOLINTNEXTLINE(clang-analyzer-core.NullDereference) - vptr of a live object is never null
    void* orig_fn = (*(void***)((char*)&obj))[0];
    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    int count_before = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        count_before = r.count;
    }

    {
        hp::AgentContext ctx("test-ctx-revertall-mixed");
        using IntFn = int (*)();
        auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 4);
        auto& bad = ctx.patch_inline<IntFn>("libc", "__hp_ctx_revertall_bad", inline_fail_hook);
        CHECK(good.is_active());
        CHECK_FALSE(bad.is_active());
        ctx.revert_all();
        CHECK((*(void***)((char*)&obj))[0] == orig_fn);
    }

    CHECK((*(void***)((char*)&obj))[0] == orig_fn);
    {
        std::lock_guard<std::mutex> guard(r.lock);
        bool count_ok = (r.count == count_before) || (r.count == count_before + 1);
        CHECK(count_ok);
        bool found_instance = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void***)&obj) {
                found_instance = true;
                CHECK_FALSE(r.entries[i].active);
            }
        }
        CHECK(found_instance);
    }
}

TEST_CASE("AgentContext over patch limit still reverts overflow patch on destruction") {
    struct Tiny {
        virtual int f() { return 1; }
        virtual ~Tiny() {}
    };
    static Tiny arr[65];
    struct H {
        static int fn(void*) { return 77; }
    };

    void* orig_last = (*(void***)((char*)&arr[64]))[0];
    hp::InstanceVtablePatch* overflow = nullptr;

    {
        hp::AgentContext ctx("test-ctx-overflow-revert");
        for (int i = 0; i < 64; i++) {
            auto& p = ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 3);
            REQUIRE(p.is_active());
        }

        overflow = &ctx.patch_instance_vtable(&arr[64], 0, (void*)H::fn, 3);
        REQUIRE(overflow != nullptr);
        REQUIRE(overflow->is_active());
    }

    CHECK((*(void***)((char*)&arr[64]))[0] == orig_last);
    if ((*(void***)((char*)&arr[64]))[0] != orig_last && overflow) {
        overflow->revert();
    }
}

TEST_CASE("AgentContext overflow patch is still tracked in global registry") {
    struct Tiny {
        virtual int f() { return 1; }
        virtual ~Tiny() {}
    };
    static Tiny arr[65];
    struct H {
        static int fn(void*) { return 77; }
    };

    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    {
        hp::AgentContext ctx("test-ctx-overflow-registry");
        for (int i = 0; i < 65; i++) {
            auto& p = ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 3);
            REQUIRE(p.is_active());
        }

        std::lock_guard<std::mutex> guard(r.lock);
        int active = 0;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].active) active++;
        }
        CHECK(active >= 65);
    }
}

#endif // !HOTPATCH_TEST_AGENT
