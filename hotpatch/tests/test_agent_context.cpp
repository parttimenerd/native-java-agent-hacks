#include "hotpatch.h"
#include <cstring>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

struct Greet { virtual int hello() { return 1; } virtual ~Greet() {} };
struct GreetChild : Greet { int hello() override { return 2; } };
static int hook_hello(void* /*self*/) { return 99; }

TEST_CASE("AgentContext default-constructed: ok() true, error empty") {
    hp::AgentContext ctx("test-ctx-empty");
    CHECK(ctx.ok());
    CHECK(ctx.error_message().empty());
}

TEST_CASE("AgentContext failing patch: ok() false, error_message non-empty") {
    hp::AgentContext ctx("test-ctx-fail");
    using IntFn = int(*)();
    auto& p = ctx.patch_inline<IntFn>("libc", "__hp_no_such_symbol_xyz", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(ctx.error_message().empty());
    CHECK_FALSE(p.is_active());
}

TEST_CASE("AgentContext error_message contains the failing symbol name") {
    hp::AgentContext ctx("test-ctx-sym-in-errmsg");
    using IntFn = int(*)();
    ctx.patch_inline<IntFn>("libc", "__hp_sym_in_errmsg_xyz", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    std::string_view msg = ctx.error_message();
    CHECK(msg.find("__hp_sym_in_errmsg_xyz") != std::string_view::npos);
}

TEST_CASE("AgentContext all patches attempted even after failure") {
    hp::AgentContext ctx("test-ctx-all");
    using IntFn = int(*)();
    auto& p1 = ctx.patch_inline<IntFn>("libc", "__hp_bad1", (IntFn)hook_hello);
    auto& p2 = ctx.patch_inline<IntFn>("libc", "__hp_bad2", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p1.is_active());
    CHECK_FALSE(p2.is_active());
    CHECK(!ctx.error_message().empty());
}

TEST_CASE("AgentContext mix of passing and failing patches") {
    hp::AgentContext ctx("test-ctx-mix");
    GreetChild obj;
    using IntFn = int(*)();
    auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
    auto& bad  = ctx.patch_inline<IntFn>("libc", "__hp_nonexistent", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    CHECK(good.is_active());
    CHECK_FALSE(bad.is_active());
}

TEST_CASE("AgentContext destructor reverts active patches") {
    GreetChild obj;
    void* orig_fn = (*(void***)((char*)&obj))[0];
    {
        hp::AgentContext ctx("test-ctx-dtor");
        auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
        CHECK(p.is_active());
    }
    void* after_fn = (*(void***)((char*)&obj))[0];
    CHECK(after_fn == orig_fn);
}

TEST_CASE("Two sequential AgentContext objects do not interfere") {
    GreetChild obj;
    void* orig_fn = (*(void***)((char*)&obj))[0];
    {
        hp::AgentContext ctx1("test-ctx-seq1");
        ctx1.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
    }
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);
    {
        hp::AgentContext ctx2("test-ctx-seq2");
        ctx2.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
        CHECK(ctx2.ok());
    }
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);
}

TEST_CASE("AgentContext revert_all is idempotent (callable multiple times)") {
    GreetChild obj;
    void* orig_fn = (*(void***)((char*)&obj))[0];
    hp::AgentContext ctx("test-ctx-revertall");
    ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
    ctx.revert_all();
    ctx.revert_all();  // second call must not crash
    CHECK((*(void***)((char*)&obj))[0] == orig_fn);
}

TEST_CASE("AgentContext error_message on second (ignored) failure stays at first symbol") {
    hp::AgentContext ctx("test-ctx-first-err");
    using IntFn = int(*)();
    ctx.patch_inline<IntFn>("libc", "__hp_first_bad_sym",  (IntFn)hook_hello);
    ctx.patch_inline<IntFn>("libc", "__hp_second_bad_sym", (IntFn)hook_hello);
    // error_message should name the *first* failing symbol
    CHECK(ctx.error_message().find("__hp_first_bad_sym") != std::string_view::npos);
}

TEST_CASE("AgentContext with successful patch then failed patch: ok() false") {
    GreetChild obj;
    hp::AgentContext ctx("test-ctx-ok-then-fail");
    using IntFn = int(*)();
    auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
    ctx.patch_inline<IntFn>("libc", "__hp_bad_after_good", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    CHECK(good.is_active());
}

#endif // !HOTPATCH_TEST_AGENT
