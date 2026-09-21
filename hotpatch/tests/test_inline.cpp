#include "hotpatch.h"

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

__attribute__((noinline)) static int original_fn() {
    volatile int x = 42;
    return x;
}

static int hook_fn() { return 99; }

TEST_CASE("patch_inline with unknown symbol returns inactive patch") {
    hp::AgentContext ctx("test-inline-fail");
    using IntFn = int(*)();
    auto& p = ctx.patch_inline<IntFn>("libc", "__hp_nonexistent_fn_xyz", hook_fn);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p.is_active());
    CHECK(p.orig == nullptr);
}

#endif // !HOTPATCH_TEST_AGENT
