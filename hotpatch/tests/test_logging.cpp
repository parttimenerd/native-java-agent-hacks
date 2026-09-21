#include "hotpatch.h"
#include <cstdlib>
#include <cstring>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

TEST_CASE("parse_log_level: quiet -> 0") {
    CHECK(hp::parse_log_level("quiet") == 0);
}
TEST_CASE("parse_log_level: verbose -> 2") {
    CHECK(hp::parse_log_level("verbose") == 2);
}
TEST_CASE("parse_log_level: trace -> 3") {
    CHECK(hp::parse_log_level("trace") == 3);
}
TEST_CASE("parse_log_level: nullptr -> 1 (no env)") {
    unsetenv("HOTPATCH_LOG");
    CHECK(hp::parse_log_level(nullptr) == 1);
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=debug -> 2") {
    setenv("HOTPATCH_LOG", "debug", 1);
    CHECK(hp::parse_log_level(nullptr) == 2);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=error -> 0") {
    setenv("HOTPATCH_LOG", "error", 1);
    CHECK(hp::parse_log_level(nullptr) == 0);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=trace -> 3") {
    setenv("HOTPATCH_LOG", "trace", 1);
    CHECK(hp::parse_log_level(nullptr) == 3);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=warn -> 0") {
    setenv("HOTPATCH_LOG", "warn", 1);
    CHECK(hp::parse_log_level(nullptr) == 0);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=info -> 1") {
    setenv("HOTPATCH_LOG", "info", 1);
    CHECK(hp::parse_log_level(nullptr) == 1);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: agent options override HOTPATCH_LOG") {
    setenv("HOTPATCH_LOG", "error", 1);
    CHECK(hp::parse_log_level("verbose") == 2);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: unknown HOTPATCH_LOG value -> 1 (default)") {
    setenv("HOTPATCH_LOG", "unknown_level_xyz", 1);
    CHECK(hp::parse_log_level(nullptr) == 1);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: empty string options -> reads env (default 1)") {
    unsetenv("HOTPATCH_LOG");
    CHECK(hp::parse_log_level("") == 1);
}
TEST_CASE("parse_log_level: empty HOTPATCH_LOG string -> 1 (default)") {
    setenv("HOTPATCH_LOG", "", 1);
    CHECK(hp::parse_log_level(nullptr) == 1);
    unsetenv("HOTPATCH_LOG");
}

TEST_CASE("log_patch_inventory: no crash when no active patches") {
    hp::log_patch_inventory();
}

static void log_inv_hook(void*) {}

TEST_CASE("log_patch_inventory: no crash with active instance patches") {
    struct Tiny { virtual void f(){} virtual ~Tiny(){} };
    static Tiny obj1, obj2;
    hp::AgentContext ctx("test-inventory-active");
    ctx.patch_instance_vtable(&obj1, 0, (void*)log_inv_hook, 4);
    ctx.patch_instance_vtable(&obj2, 0, (void*)log_inv_hook, 4);
    hp::log_patch_inventory();  // should log 2 active patches, no crash
}

TEST_CASE("log_patch_inventory: no crash after revert_all") {
    struct Tiny { virtual void f(){} virtual ~Tiny(){} };
    Tiny obj;
    {
        hp::AgentContext ctx("test-inventory-reverted");
        ctx.patch_instance_vtable(&obj, 0, (void*)log_inv_hook, 4);
        ctx.revert_all();
        hp::log_patch_inventory();  // registry shows deactivated entries — no crash
    }
}

TEST_CASE("patch registry: 64 patches accepted") {
    struct Tiny { virtual void f(){} virtual ~Tiny(){} };
    static Tiny arr[64];
    struct H { static void fn(void*) {} };
    hp::AgentContext ctx("test-registry-max");
    for (int i = 0; i < 64; i++) {
        ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 4);
    }
    CHECK(true);  // no crash = pass
}

#ifdef HP_USE_SPDLOG
TEST_CASE("init_logging: calling twice is a no-op") {
    hp::init_logging();
    hp::init_logging();
    CHECK(spdlog::get("hotpatch") != nullptr);
}
#endif

#endif // !HOTPATCH_TEST_AGENT
