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
TEST_CASE("parse_log_level: agent options override HOTPATCH_LOG") {
    setenv("HOTPATCH_LOG", "error", 1);
    CHECK(hp::parse_log_level("verbose") == 2);
    unsetenv("HOTPATCH_LOG");
}

TEST_CASE("log_patch_inventory: no crash") {
    hp::log_patch_inventory();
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
