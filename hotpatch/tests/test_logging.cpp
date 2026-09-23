#include "hotpatch.h"
#include <cstdlib>
#include <cstring>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

#ifdef HP_USE_SPDLOG
#include <memory>
#include <sstream>
#include <string>
#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#endif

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
    struct Tiny {
        virtual void f() {}
        virtual ~Tiny() {}
    };
    static Tiny obj1, obj2;
    hp::AgentContext ctx("test-inventory-active");
    ctx.patch_instance_vtable(&obj1, 0, (void*)log_inv_hook, 3);
    ctx.patch_instance_vtable(&obj2, 0, (void*)log_inv_hook, 3);
    hp::log_patch_inventory(); // should log 2 active patches, no crash
}

TEST_CASE("log_patch_inventory: no crash after revert_all") {
    struct Tiny {
        virtual void f() {}
        virtual ~Tiny() {}
    };
    Tiny obj;
    {
        hp::AgentContext ctx("test-inventory-reverted");
        ctx.patch_instance_vtable(&obj, 0, (void*)log_inv_hook, 3);
        ctx.revert_all();
        hp::log_patch_inventory(); // registry shows deactivated entries — no crash
    }
}

TEST_CASE("patch registry: 64 patches accepted") {
    struct Tiny {
        virtual void f() {}
        virtual ~Tiny() {}
    };
    static Tiny arr[64];
    struct H {
        static void fn(void*) {}
    };
    hp::AgentContext ctx("test-registry-max");
    for (int i = 0; i < 64; i++) {
        ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 3);
    }
    CHECK(true); // no crash = pass
}

#ifdef HP_USE_SPDLOG
static int count_occurrences(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return 0;
    int count = 0;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

TEST_CASE("init_logging: calling twice is a no-op") {
    hp::init_logging();
    hp::init_logging();
    CHECK(spdlog::get("hotpatch") != nullptr);
}

TEST_CASE("spdlog-backed HP_INFO preserves printf-style interpolation") {
    auto original = spdlog::get("hotpatch");
    if (original) {
        spdlog::drop("hotpatch");
    }
    std::ostringstream oss;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(oss);
    auto logger = std::make_shared<spdlog::logger>("hotpatch", sink);
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::trace);
    spdlog::register_logger(logger);

    HP_INFO("value=%d symbol=%s", 7, "ok");
    logger->flush();

    CHECK(oss.str().find("value=7 symbol=ok") != std::string::npos);

    spdlog::drop("hotpatch");
    if (original) {
        spdlog::register_logger(original);
    }
}

TEST_CASE("AgentContext revert_all logs actual active patch count") {
    auto original = spdlog::get("hotpatch");
    if (original) {
        spdlog::drop("hotpatch");
    }
    std::ostringstream oss;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(oss);
    auto logger = std::make_shared<spdlog::logger>("hotpatch", sink);
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::trace);
    spdlog::register_logger(logger);

    struct Tiny {
        virtual int f() { return 1; }
        virtual ~Tiny() {}
    };
    Tiny obj;
    {
        hp::AgentContext ctx("test-revert-count");
        auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)log_inv_hook, 3);
        REQUIRE(good.is_active());
        ctx.revert_all();
        CHECK_FALSE(good.is_active());
    }

    logger->flush();
    CHECK(oss.str().find("test-revert-count: 1 patches reverted") != std::string::npos);

    spdlog::drop("hotpatch");
    if (original) {
        spdlog::register_logger(original);
    }
}

TEST_CASE("log_patch_inventory logs exact 65 active patch count") {
    auto original = spdlog::get("hotpatch");
    if (original) {
        spdlog::drop("hotpatch");
    }
    std::ostringstream oss;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(oss);
    auto logger = std::make_shared<spdlog::logger>("hotpatch", sink);
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::trace);
    spdlog::register_logger(logger);

    struct Tiny {
        virtual int f() { return 1; }
        virtual ~Tiny() {}
    };
    static Tiny arr[65];
    {
        hp::AgentContext ctx("test-inventory-65");
        for (int i = 0; i < 65; i++) {
            auto& p = ctx.patch_instance_vtable(&arr[i], 0, (void*)log_inv_hook, 3);
            REQUIRE(p.is_active());
        }
        hp::log_patch_inventory();
    }

    logger->flush();
    const std::string out = oss.str();
    CHECK(out.find("65 active patches") != std::string::npos);
    CHECK(count_occurrences(out, "[ACTIVE]") == 65);

    spdlog::drop("hotpatch");
    if (original) {
        spdlog::register_logger(original);
    }
}

TEST_CASE("log_patch_inventory active counts track revert holes and reuse") {
    auto original = spdlog::get("hotpatch");
    if (original) {
        spdlog::drop("hotpatch");
    }

    struct Tiny {
        virtual int f() { return 1; }
        virtual ~Tiny() {}
    };
    static Tiny arr[4];

    // Three separate capture buffers — one per inventory call.
    auto make_logger = [](std::ostringstream& oss) -> std::shared_ptr<spdlog::logger> {
        auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(oss);
        auto logger = std::make_shared<spdlog::logger>("hotpatch", sink);
        logger->set_pattern("%v");
        logger->set_level(spdlog::level::trace);
        return logger;
    };

    // Capture call 1 (a, b, c active)
    std::ostringstream oss1;
    {
        auto logger = make_logger(oss1);
        spdlog::register_logger(logger);
        hp::InstanceVtablePatch a, b, c;
        REQUIRE(a.apply(&arr[0], 0, (void*)log_inv_hook, 3));
        REQUIRE(b.apply(&arr[1], 0, (void*)log_inv_hook, 3));
        REQUIRE(c.apply(&arr[2], 0, (void*)log_inv_hook, 3));
        hp::log_patch_inventory();
        logger->flush();
        spdlog::drop("hotpatch");
        // extract the count from the output
        std::string s1 = oss1.str();
        // b is about to be reverted; a and c remain active via destructors
        // We'll capture the count from the " N active patches" line
        // and reuse b's slot for d.
        b.revert();

        // Capture call 2 (a, c active — b reverted)
        std::ostringstream oss2;
        auto logger2 = make_logger(oss2);
        spdlog::register_logger(logger2);
        hp::log_patch_inventory();
        logger2->flush();
        spdlog::drop("hotpatch");

        // Capture call 3 (a, c, d active — d reuses b's slot)
        hp::InstanceVtablePatch d;
        REQUIRE(d.apply(&arr[3], 0, (void*)log_inv_hook, 3));
        std::ostringstream oss3;
        auto logger3 = make_logger(oss3);
        spdlog::register_logger(logger3);
        hp::log_patch_inventory();
        logger3->flush();
        spdlog::drop("hotpatch");

        // Extract counts from each output
        // Find the "N active patches" line in each buffer
        auto get_count = [](const std::string& s) -> int {
            size_t pos = s.rfind(" active patches");
            if (pos == std::string::npos) return -1;
            size_t start = s.rfind("=== ", pos);
            if (start == std::string::npos) return -1;
            return std::stoi(s.substr(start + 4));
        };

        int count1 = get_count(s1);
        int count2 = get_count(oss2.str());
        int count3 = get_count(oss3.str());

        // count2 must be exactly 1 less than count1 (b reverted)
        CHECK(count1 >= 3);
        CHECK(count2 == count1 - 1);
        // count3 must equal count1 (b's slot reused by d — no net change)
        CHECK(count3 == count1);
    }

    if (original) {
        spdlog::register_logger(original);
    }
}
#endif

#endif // !HOTPATCH_TEST_AGENT
