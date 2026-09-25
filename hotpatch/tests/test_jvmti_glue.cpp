// Tests for the checked JVMTI lifecycle glue in hotpatch_jni.h (rule 10).
// Builds a fake jvmtiEnv in pure userspace — a JVMTI env is just a pointer
// to a function table, so tests populate the three slots the helpers call
// (AddCapabilities / SetEventCallbacks / SetEventNotificationMode) and
// observe calls, short-circuit behaviour, and error logging.

#include "hotpatch.h"

#ifndef HOTPATCH_TEST_AGENT

#include "hotpatch_jni.h"
#include "doctest/doctest.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <unistd.h>
#include <vector>

#ifdef HP_USE_SPDLOG
#include <memory>
#include <sstream>
#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#endif

namespace {

// Capture everything fn writes to the HP_ERR/HP_* channels, on BOTH logging
// backends: the fprintf backend writes to fd 2 (redirect it to a temp file);
// the spdlog backend routes through the "hotpatch" named logger (swap in an
// ostream sink, mirroring test_logging.cpp).  printf-style verbs interpolate
// on both backends thanks to hp::format_printf (see hotpatch.h).
std::string capture_hp_log(const std::function<void()>& fn) {
#ifdef HP_USE_SPDLOG
    auto original = spdlog::get("hotpatch");
    if (original) spdlog::drop("hotpatch");
    std::ostringstream oss;
    auto logger = std::make_shared<spdlog::logger>(
        "hotpatch", std::make_shared<spdlog::sinks::ostream_sink_mt>(oss));
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::trace);
    spdlog::register_logger(logger);
    fn();
    logger->flush();
    spdlog::drop("hotpatch");
    if (original) spdlog::register_logger(original);
    return oss.str();
#else
    std::fflush(stderr);
    char tmpl[] = "/tmp/hp_glue_stderr_XXXXXX";
    int tmp_fd = mkstemp(tmpl);
    if (tmp_fd < 0) return {};
    int saved_fd = dup(STDERR_FILENO);
    dup2(tmp_fd, STDERR_FILENO);
    fn();
    std::fflush(stderr);
    dup2(saved_fd, STDERR_FILENO);
    close(saved_fd);
    std::string out;
    lseek(tmp_fd, 0, SEEK_SET);
    char buf[4096];
    ssize_t r = 0;
    while ((r = read(tmp_fd, buf, sizeof buf)) > 0)
        out.append(buf, static_cast<size_t>(r));
    close(tmp_fd);
    unlink(tmpl);
    return out;
#endif
}

// Assert captured log output contains a substring (same text on both backends).
#define want_log(log, sub) CHECK((log).find(sub) != std::string::npos)

// Fake JVMTI environment: real struct layout from jvmti.h, with only the
// slots the glue uses populated. Forwarding stubs record calls/results on the
// currently-active fake.
struct FakeJvmti {
    jvmtiInterface_1 functions{};
    _jvmtiEnv env_storage{};

    int add_caps_calls = 0;
    int set_cbs_calls = 0;
    size_t last_cbs_size = 0;
    std::vector<jvmtiEvent> mode_orders; // events enabled via SetEventNotificationMode, in order
    jvmtiError add_caps_result = JVMTI_ERROR_NONE;
    jvmtiError set_cbs_result = JVMTI_ERROR_NONE;
    jvmtiEvent fail_event = static_cast<jvmtiEvent>(0); // when set, that event reports failure
    jvmtiError fail_event_result = JVMTI_ERROR_NONE;

    FakeJvmti() { env_storage.functions = &functions; }

    static jvmtiError JNICALL on_add_capabilities(jvmtiEnv* /*env*/,
                                                  const jvmtiCapabilities* caps) {
        CHECK(caps != nullptr);
        g_current->add_caps_calls++;
        return g_current->add_caps_result;
    }

    static jvmtiError JNICALL on_set_event_callbacks(jvmtiEnv* /*env*/,
                                                     const jvmtiEventCallbacks* cbs, jint size) {
        CHECK(cbs != nullptr);
        g_current->set_cbs_calls++;
        g_current->last_cbs_size = static_cast<size_t>(size);
        return g_current->set_cbs_result;
    }

    static jvmtiError JNICALL on_set_event_notification_mode(jvmtiEnv* /*env*/, jvmtiEventMode mode,
                                                             jvmtiEvent event_type,
                                                             jthread /*thread*/, ...) {
        CHECK(mode == JVMTI_ENABLE);
        g_current->mode_orders.push_back(event_type);
        if (event_type == g_current->fail_event) return g_current->fail_event_result;
        return JVMTI_ERROR_NONE;
    }

    static FakeJvmti* g_current;
};
FakeJvmti* FakeJvmti::g_current = nullptr;

struct FakeEnvGuard {
    FakeJvmti fake;
    jvmtiEnv* env;

    FakeEnvGuard() : env(&fake.env_storage) {
        FakeJvmti::g_current = &fake;
        fake.functions.AddCapabilities = &FakeJvmti::on_add_capabilities;
        fake.functions.SetEventCallbacks = &FakeJvmti::on_set_event_callbacks;
        fake.functions.SetEventNotificationMode = &FakeJvmti::on_set_event_notification_mode;
    }
    ~FakeEnvGuard() { FakeJvmti::g_current = nullptr; }
};

} // namespace

// ---------------------------------------------------------------- name tables

TEST_CASE("jvmti_event_name: every fleet-used event has a suffix name") {
    // jvmti_event_name returns the suffix; the wrappers print "JVMTI_EVENT_<suffix>".
    struct {
        jvmtiEvent event;
        const char* suffix;
    } cases[] = {
        {JVMTI_EVENT_VM_INIT, "VM_INIT"},
        {JVMTI_EVENT_VM_DEATH, "VM_DEATH"},
        {JVMTI_EVENT_CLASS_PREPARE, "CLASS_PREPARE"},
        {JVMTI_EVENT_EXCEPTION, "EXCEPTION"},
        {JVMTI_EVENT_THREAD_START, "THREAD_START"},
        {JVMTI_EVENT_THREAD_END, "THREAD_END"},
        {JVMTI_EVENT_GARBAGE_COLLECTION_START, "GARBAGE_COLLECTION_START"},
        {JVMTI_EVENT_GARBAGE_COLLECTION_FINISH, "GARBAGE_COLLECTION_FINISH"},
    };
    for (const auto& c : cases) {
        const std::string name = hp::jvmti_event_name(c.event);
        CHECK(name == std::string(c.suffix));
    }
}

TEST_CASE("jvmti_event_name: unknown value is flagged as unknown") {
    const std::string name = hp::jvmti_event_name(static_cast<jvmtiEvent>(0));
    CHECK(name.find("unknown"));
}

TEST_CASE("jvmti_error_name: every error reachable from the glue has a suffix name") {
    struct {
        jvmtiError err;
        const char* suffix;
    } cases[] = {
        {JVMTI_ERROR_NONE, "NONE"},
        {JVMTI_ERROR_INVALID_THREAD, "INVALID_THREAD"},
        {JVMTI_ERROR_INVALID_EVENT_TYPE, "INVALID_EVENT_TYPE"},
        {JVMTI_ERROR_MUST_POSSESS_CAPABILITY, "MUST_POSSESS_CAPABILITY"},
        {JVMTI_ERROR_NOT_AVAILABLE, "NOT_AVAILABLE"},
        {JVMTI_ERROR_ILLEGAL_ARGUMENT, "ILLEGAL_ARGUMENT"},
        {JVMTI_ERROR_NULL_POINTER, "NULL_POINTER"},
        {JVMTI_ERROR_WRONG_PHASE, "WRONG_PHASE"},
        {JVMTI_ERROR_INTERNAL, "INTERNAL"},
    };
    for (const auto& c : cases) {
        const std::string name = hp::jvmti_error_name(c.err);
        CHECK(name == std::string(c.suffix));
    }
}

TEST_CASE("jvmti_error_name: unknown code is flagged as unknown") {
    const std::string name = hp::jvmti_error_name(static_cast<jvmtiError>(1));
    CHECK(name.find("unknown"));
}

// ------------------------------------------------------------------ capabilities

TEST_CASE("add_capabilities succeeds: returns true, one JVMTI call") {
    FakeEnvGuard g;
    jvmtiCapabilities caps{};
    caps.can_tag_objects = 1;
    CHECK(hp::add_capabilities(g.env, "agent", &caps));
    CHECK(g.fake.add_caps_calls == 1);
}

TEST_CASE("add_capabilities fails: returns false, logs tag and error name") {
    FakeEnvGuard g;
    g.fake.add_caps_result = JVMTI_ERROR_MUST_POSSESS_CAPABILITY;
    jvmtiCapabilities caps{};
    std::string log =
        capture_hp_log([&] { CHECK(!hp::add_capabilities(g.env, "tty_hijack", &caps)); });
    want_log(log, "tty_hijack");
    want_log(log, "AddCapabilities");
    want_log(log, "JVMTI_ERROR_MUST_POSSESS_CAPABILITY (99)");
}

TEST_CASE("add_capabilities: jvmti nullptr returns false immediately") {
    std::string log =
        capture_hp_log([&] { CHECK(!hp::add_capabilities(nullptr, "agent", nullptr)); });
    want_log(log, "add_capabilities: null jvmtiEnv");
}
// ------------------------------------------------------------------ callbacks

TEST_CASE("set_event_callbacks succeeds: returns true, real size forwarded") {
    FakeEnvGuard g;
    jvmtiEventCallbacks cbs{};
    CHECK(hp::set_event_callbacks(g.env, "agent", cbs));
    CHECK(g.fake.set_cbs_calls == 1);
    CHECK(g.fake.last_cbs_size == sizeof(jvmtiEventCallbacks));
}

TEST_CASE("set_event_callbacks fails: logs tag and error name") {
    FakeEnvGuard g;
    g.fake.set_cbs_result = JVMTI_ERROR_NOT_AVAILABLE;
    jvmtiEventCallbacks cbs{};
    std::string log =
        capture_hp_log([&] { CHECK(!hp::set_event_callbacks(g.env, "gc_toggle", cbs)); });
    want_log(log, "gc_toggle");
    want_log(log, "SetEventCallbacks");
    want_log(log, "JVMTI_ERROR_NOT_AVAILABLE (98)");
}

TEST_CASE("set_event_callbacks: jvmti nullptr returns false") {
    jvmtiEventCallbacks cbs{};
    std::string log =
        capture_hp_log([&] { CHECK(!hp::set_event_callbacks(nullptr, "agent", cbs)); });
    want_log(log, "set_event_callbacks: null jvmtiEnv");
}

// ------------------------------------------------------------------ events

TEST_CASE("enable_events all succeed: true, all events enabled in order") {
    FakeEnvGuard g;
    CHECK(hp::enable_events(
        g.env, "agent", {JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_EXCEPTION}));
    CHECK(g.fake.mode_orders.size() == 3);
    CHECK(g.fake.mode_orders[0] == JVMTI_EVENT_CLASS_PREPARE);
    CHECK(g.fake.mode_orders[2] == JVMTI_EVENT_EXCEPTION);
}

TEST_CASE("enable_events short-circuits: stop after first failure, log names the failing event") {
    FakeEnvGuard g;
    g.fake.fail_event = JVMTI_EVENT_EXCEPTION;
    g.fake.fail_event_result = JVMTI_ERROR_INVALID_EVENT_TYPE;
    std::string log = capture_hp_log([&] {
        CHECK(!hp::enable_events(
            g.env, "safepoint_logger",
            {JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_EXCEPTION, JVMTI_EVENT_VM_DEATH}));
    });
    // VM_DEATH never requested: enabling failed on EXCEPTION (middle event).
    CHECK(g.fake.mode_orders.size() == 2);
    want_log(log, "safepoint_logger");
    want_log(log, "JVMTI_EVENT_EXCEPTION");
    want_log(log, "JVMTI_ERROR_INVALID_EVENT_TYPE (102)");
}

TEST_CASE("enable_events empty list: true, no JVMTI calls") {
    FakeEnvGuard g;
    CHECK(hp::enable_events(g.env, "agent", {}));
    CHECK(g.fake.mode_orders.empty());
}

TEST_CASE("enable_events: jvmti nullptr returns false") {
    std::string log = capture_hp_log(
        [&] { CHECK(!hp::enable_events(nullptr, "agent", {JVMTI_EVENT_VM_DEATH})); });
    want_log(log, "enable_events: null jvmtiEnv");
}

// ------------------------------------------------------------------ combo

TEST_CASE("setup_events success: callbacks installed then events enabled") {
    FakeEnvGuard g;
    jvmtiEventCallbacks cbs{};
    CHECK(hp::setup_events(g.env, "agent", cbs, {JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_VM_DEATH}));
    CHECK(g.fake.set_cbs_calls == 1);
    CHECK(g.fake.mode_orders.size() == 2);
}

TEST_CASE("setup_events: callback failure prevents any event enable") {
    FakeEnvGuard g;
    g.fake.set_cbs_result = JVMTI_ERROR_NOT_AVAILABLE;
    jvmtiEventCallbacks cbs{};
    std::string log = capture_hp_log(
        [&] { CHECK(!hp::setup_events(g.env, "npe_hijack", cbs, {JVMTI_EVENT_VM_DEATH})); });
    CHECK(g.fake.set_cbs_calls == 1);
    CHECK(g.fake.mode_orders.empty());
    want_log(log, "npe_hijack");
}

TEST_CASE("setup_events: event failure reported with named event") {
    FakeEnvGuard g;
    g.fake.fail_event = JVMTI_EVENT_VM_DEATH;
    g.fake.fail_event_result = JVMTI_ERROR_INVALID_EVENT_TYPE;
    jvmtiEventCallbacks cbs{};
    std::string log = capture_hp_log(
        [&] { CHECK(!hp::setup_events(g.env, "attachment_agent", cbs, {JVMTI_EVENT_VM_DEATH})); });
    CHECK(g.fake.mode_orders.size() == 1);
    want_log(log, "attachment_agent");
    want_log(log, "JVMTI_EVENT_VM_DEATH");
}

// ------------------------------------------------------------------ class-prepare shortcut

TEST_CASE("enable_class_prepare success: true, one enable call for CLASS_PREPARE") {
    FakeEnvGuard g;
    CHECK(hp::enable_class_prepare(g.env, "profiler"));
    CHECK(g.fake.mode_orders.size() == 1);
    CHECK(g.fake.mode_orders[0] == JVMTI_EVENT_CLASS_PREPARE);
}

TEST_CASE("enable_class_prepare failure: false with agent tag in the log") {
    FakeEnvGuard g;
    g.fake.fail_event = JVMTI_EVENT_CLASS_PREPARE;
    g.fake.fail_event_result = JVMTI_ERROR_INVALID_EVENT_TYPE;
    std::string log = capture_hp_log([&] { CHECK(!hp::enable_class_prepare(g.env, "metrics")); });
    want_log(log, "metrics");
    want_log(log, "JVMTI_EVENT_CLASS_PREPARE");
}

TEST_CASE("enable_class_prepare: jvmti nullptr returns false") {
    std::string log = capture_hp_log([&] { CHECK(!hp::enable_class_prepare(nullptr, "agent")); });
    want_log(log, "enable_class_prepare: null jvmtiEnv");
}

#endif // !HOTPATCH_TEST_AGENT
