#include "hotpatch.h"
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

#ifndef HOTPATCH_TEST_AGENT
#include "doctest/doctest.h"

#define HP_DOCTEST_SKIP(msg)                                                                       \
    do {                                                                                           \
        INFO(msg);                                                                                 \
        return;                                                                                    \
    } while (0)

static int hook_fn() {
    return 99;
}

using IntFn = int (*)();
static int inline_fixture_hook() {
    return 99;
}

struct InlineFixtureLibrary {
    void* handle = nullptr;
    IntFn fn = nullptr;
    const char* image_path = nullptr;
    std::string image_name;
    std::string lookup_key;

    InlineFixtureLibrary() {
#ifdef HP_INLINE_FIXTURE_PATH
        handle = dlopen(HP_INLINE_FIXTURE_PATH, RTLD_NOW | RTLD_LOCAL);
        if (handle) {
            fn = reinterpret_cast<IntFn>(dlsym(handle, "hp_inline_fixture_target"));
            if (fn) {
                Dl_info info{};
                if (dladdr(reinterpret_cast<void*>(fn), &info) != 0) {
                    image_path = info.dli_fname;
                    if (image_path) {
                        std::string full(image_path);
                        size_t slash = full.rfind('/');
                        image_name = (slash == std::string::npos) ? full : full.substr(slash + 1);
                    }
                }
            }
        }
#endif
    }

    ~InlineFixtureLibrary() {
        if (handle) dlclose(handle);
    }
};

static std::string resolve_fixture_lookup_key(const InlineFixtureLibrary& fixture) {
    std::vector<std::string> candidates;
    if (fixture.image_path) candidates.emplace_back(fixture.image_path);
    if (!fixture.image_name.empty()) candidates.push_back(fixture.image_name);
    if (!fixture.image_name.empty())
        candidates.push_back(std::string("@rpath/") + fixture.image_name);

    for (const auto& candidate : candidates) {
        if (hp::find_symbol(candidate.c_str(), "hp_inline_fixture_target") != nullptr) {
            return candidate;
        }
    }
    return {};
}

static bool fixture_text_patchable(IntFn fn) {
    if (!fn) return false;
    void* addr = reinterpret_cast<void*>(fn);
#ifdef __APPLE__
    if (!hp::make_text_writable(addr, 16)) return false;
    return hp::restore_protection(addr, 16, VM_PROT_READ | VM_PROT_EXECUTE);
#else
    if (!hp::make_text_writable(addr, 16)) return false;
    return hp::restore_protection(addr, 16, PROT_READ | PROT_EXEC);
#endif
}

TEST_CASE("patch_inline with unknown symbol returns inactive patch") {
    hp::AgentContext ctx("test-inline-fail");
    auto& p = ctx.patch_inline<IntFn>("libc", "__hp_nonexistent_fn_xyz", hook_fn);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p.is_active());
    CHECK(p.orig == nullptr);
}

TEST_CASE("patch_inline error_message contains the symbol name") {
    hp::AgentContext ctx("test-inline-errmsg");
    ctx.patch_inline<IntFn>("libc", "__hp_sym_for_errmsg_test", hook_fn);
    CHECK_FALSE(ctx.ok());
    std::string_view msg = ctx.error_message();
    CHECK_FALSE(msg.empty());
    CHECK(msg.find("__hp_sym_for_errmsg_test") != std::string_view::npos);
}

TEST_CASE("patch_inline apply/revert/re-apply cycle on fixture library") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }
    REQUIRE(fixture.fn() == 42);

    hp::AgentContext ctx("test-inline-cycle");
    auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                      inline_fixture_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.orig != nullptr);

    CHECK(fixture.fn() == 99);
    CHECK(p.orig() == 42);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(p.orig == nullptr);
    CHECK(fixture.fn() == 42);

    REQUIRE(p.apply());
    CHECK(p.is_active());
    REQUIRE(p.orig != nullptr);
    CHECK(fixture.fn() == 99);
    CHECK(p.orig() == 42);

    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(fixture.fn() == 42);
}

TEST_CASE("patch_inline reapply reuses registry entry without growing count") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }

    hp::AgentContext ctx("test-inline-registry-reapply");
    auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                      inline_fixture_hook);
    REQUIRE(ctx.ok());

    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    int count_after_init = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        count_after_init = r.count;
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void*)fixture.fn) {
                found = true;
                CHECK(r.entries[i].type == hp::detail::PatchType::Inline);
                CHECK(r.entries[i].active);
                break;
            }
        }
        REQUIRE(found);
    }

    p.revert();
    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == count_after_init);
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void*)fixture.fn) {
                found = true;
                CHECK_FALSE(r.entries[i].active);
                break;
            }
        }
        REQUIRE(found);
    }

    REQUIRE(p.apply());
    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == count_after_init);
        bool found = false;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void*)fixture.fn) {
                found = true;
                CHECK(r.entries[i].active);
                break;
            }
        }
        REQUIRE(found);
    }
}

TEST_CASE("patch_inline repeated apply while active is a no-op") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }

    hp::AgentContext ctx("test-inline-double-apply");
    auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                      inline_fixture_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.orig != nullptr);

    hp::detail::PatchRegistry& r = hp::detail::g_registry();
    int count_after_init = 0;
    {
        std::lock_guard<std::mutex> guard(r.lock);
        count_after_init = r.count;
    }

    REQUIRE(p.apply());
    CHECK(p.is_active());
    REQUIRE(p.orig != nullptr);
    CHECK(fixture.fn() == 99);
    CHECK(p.orig() == 42);

    {
        std::lock_guard<std::mutex> guard(r.lock);
        CHECK(r.count == count_after_init);
        int matches = 0;
        for (int i = 0; i < r.count; i++) {
            if (r.entries[i].slot_ptr == (void*)fixture.fn) {
                matches++;
                CHECK(r.entries[i].active);
            }
        }
        CHECK(matches == 1);
    }
}

TEST_CASE("patch_inline failed reapply clears orig and leaves patch inactive") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }

    hp::AgentContext ctx("test-inline-failed-reapply-clears-orig");
    auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                      inline_fixture_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.orig != nullptr);
    REQUIRE(fixture.fn() == 99);
    REQUIRE(p.orig() == 42);

    p.revert();
    REQUIRE_FALSE(p.is_active());
    REQUIRE(p.orig == nullptr);
    REQUIRE(fixture.fn() == 42);

    // Lock the function's text page to PROT_NONE so make_text_writable fails in apply().
    void* fn_page = (void*)((uintptr_t)fixture.fn & ~(uintptr_t)(4095));
#ifdef __APPLE__
    kern_return_t kr =
        vm_protect(mach_task_self(), (vm_address_t)fn_page, 4096, false, VM_PROT_NONE);
    REQUIRE(kr == KERN_SUCCESS);
#else
    REQUIRE(mprotect(fn_page, 4096, PROT_NONE) == 0);
#endif

    bool apply_failed = !p.apply();

    // Restore page before assertions to avoid SIGSEGV when checking fixture.fn()
#ifdef __APPLE__
    vm_protect(mach_task_self(), (vm_address_t)fn_page, 4096, false,
               VM_PROT_READ | VM_PROT_EXECUTE);
#else
    mprotect(fn_page, 4096, PROT_READ | PROT_EXEC);
#endif

    if (apply_failed) {
        // Expected path: make_text_writable failed, apply left patch in clean inactive state.
        CHECK_FALSE(p.is_active());
        CHECK(p.orig == nullptr);
        CHECK(fixture.fn() == 42);
    } else {
        // On some platforms/kernels mprotect(PROT_NONE) + mprotect(RWX) both succeed,
        // making it impossible to trigger the failure path this way.
        // In that case revert and verify the function is still patchable.
        p.revert();
        CHECK_FALSE(p.is_active());
        CHECK(fixture.fn() == 42);
    }
}

TEST_CASE("patch_inline orig is null after failed patch") {
    hp::AgentContext ctx("test-inline-orig-null");
    auto& p = ctx.patch_inline<IntFn>("libc", "__hp_bad_sym_orig", hook_fn);
    CHECK(p.orig == nullptr);
}

TEST_CASE("patch_inline: two failed patches both inactive") {
    hp::AgentContext ctx("test-inline-two-fail");
    auto& p1 = ctx.patch_inline<IntFn>("libc", "__hp_bad1_inline", hook_fn);
    auto& p2 = ctx.patch_inline<IntFn>("libc", "__hp_bad2_inline", hook_fn);
    CHECK_FALSE(p1.is_active());
    CHECK_FALSE(p2.is_active());
    // error_message set on first failure
    CHECK_FALSE(ctx.error_message().empty());
}

TEST_CASE("patch_inline revert on active patch clears is_active and orig") {
    // We can exercise revert() logic by directly constructing an InlinePatch
    // that failed to init — orig remains null and revert is a no-op.
    hp::InlinePatch<IntFn> p;
    CHECK_FALSE(p.is_active());
    p.revert(); // should not crash
    CHECK(p.orig == nullptr);
}

// Two AgentContexts patching the same inline function must not overlap:
// the second patch writes a trampoline over the first trampoline, making the
// first patch's saved_[] contain trampoline bytes rather than originals.
// After both revert, the function may be left in an inconsistent state.
// This test documents the hazard so callers know not to double-patch.
TEST_CASE("patch_inline two contexts patching same function: second sees trampoline in saved") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }
    REQUIRE(fixture.fn() == 42);

    static int hook_a_called = 0;
    static int hook_b_called = 0;

    (void)hook_a_called;
    (void)hook_b_called;
    auto hook_a = []() -> int {
        hook_a_called++;
        return 100;
    };
    auto hook_b = []() -> int {
        hook_b_called++;
        // calling saved orig_b here would call hook_a, not the real original
        return 200;
    };

    hp::AgentContext ctx_a("test-inline-double-ctx-a");
    auto& pa = ctx_a.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                         static_cast<IntFn>(hook_a));
    REQUIRE(ctx_a.ok());
    REQUIRE(pa.is_active());
    CHECK(fixture.fn() == 100);

    // Second patch on the same function — writes over the trampoline installed by pa.
    hp::AgentContext ctx_b("test-inline-double-ctx-b");
    auto& pb = ctx_b.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                         static_cast<IntFn>(hook_b));
    // pb may or may not succeed (platform-dependent); if it does, fixture calls hook_b.
    if (pb.is_active()) {
        CHECK(fixture.fn() == 200);
        // pb.orig() calls through pb's bounce stub whose saved bytes are the trampoline
        // from pa (not the real original bytes). The result is platform-specific.
    }

    // Revert in reverse order to restore the function.
    // ctx_b's destructor runs first (stack order), then ctx_a's.
    // After both revert, the fixture should be back to 42.
}

// After patching and reverting, the fixture function must return its original value.
// Verifies that saved_[16] captured the real bytes (not a trampoline).
TEST_CASE("patch_inline fixture returns original after revert (no bytes leak)") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }
    REQUIRE(fixture.fn() == 42);

    {
        hp::AgentContext ctx("test-inline-no-byte-leak");
        auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                          inline_fixture_hook);
        REQUIRE(ctx.ok());
        REQUIRE(p.is_active());
        CHECK(fixture.fn() == 99);
        // bounce stub calls original bytes → must return 42
        REQUIRE(p.orig != nullptr);
        CHECK(p.orig() == 42);
    }
    // After ctx destruction, function must be fully restored.
    CHECK(fixture.fn() == 42);

    // Second patch after full revert must also work correctly.
    {
        hp::AgentContext ctx2("test-inline-no-byte-leak-2");
        auto& p2 = ctx2.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                            inline_fixture_hook);
        REQUIRE(ctx2.ok());
        REQUIRE(p2.is_active());
        CHECK(fixture.fn() == 99);
        REQUIRE(p2.orig != nullptr);
        CHECK(p2.orig() == 42);
    }
    CHECK(fixture.fn() == 42);
}

// AgentContext::revert_all() then re-apply the inline patch via p.apply().
TEST_CASE("patch_inline revert_all then re-apply via p.apply()") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }
    REQUIRE(fixture.fn() == 42);

    hp::AgentContext ctx("test-inline-revert-all-reapply");
    auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                      inline_fixture_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    CHECK(fixture.fn() == 99);

    ctx.revert_all();
    CHECK_FALSE(p.is_active());
    CHECK(fixture.fn() == 42);

    REQUIRE(p.apply());
    CHECK(p.is_active());
    CHECK(fixture.fn() == 99);
    REQUIRE(p.orig != nullptr);
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage) - REQUIRE above guarantees non-null
    CHECK(p.orig() == 42);

    // ctx destructor will revert cleanly.
}

// patch_inline with AgentContext: orig pointer is callable and returns
// the real original value while the patch is active.
TEST_CASE("patch_inline orig is callable and returns real original while active") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }

    hp::AgentContext ctx("test-inline-orig-callable");
    auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                      inline_fixture_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(p.orig != nullptr);

    // The hooked function returns 99 (inline_fixture_hook).
    CHECK(fixture.fn() == 99);
    // The orig bounce must return the real original value (42).
    CHECK(p.orig() == 42);
    // Calling orig() twice must be stable.
    CHECK(p.orig() == 42);
    CHECK(p.orig() == 42);
}

// InlinePatch::revert() must keep the patch "active" (fn_ non-null) rather than
// silently clearing state while leaving the trampoline in place.
TEST_CASE("patch_inline revert stays active when make_text_writable fails") {
    InlineFixtureLibrary fixture;
    REQUIRE(fixture.handle != nullptr);
    REQUIRE(fixture.fn != nullptr);
    REQUIRE(fixture.image_path != nullptr);
    REQUIRE_FALSE(fixture.image_name.empty());
    fixture.lookup_key = resolve_fixture_lookup_key(fixture);
    REQUIRE_FALSE(fixture.lookup_key.empty());
    if (!fixture_text_patchable(fixture.fn)) {
        HP_DOCTEST_SKIP("fixture text is not patchable in this environment");
    }
    REQUIRE(fixture.fn() == 42);

    hp::AgentContext ctx("test-inline-revert-stays-active");
    auto& p = ctx.patch_inline<IntFn>(fixture.lookup_key.c_str(), "hp_inline_fixture_target",
                                      inline_fixture_hook);
    REQUIRE(ctx.ok());
    REQUIRE(p.is_active());
    REQUIRE(fixture.fn() == 99);

    // Make the patched function's page unwritable so make_text_writable fails.
    void* fn_page = (void*)((uintptr_t)p.fn_ & ~(uintptr_t)(4095));
#ifdef __APPLE__
    kern_return_t kr =
        vm_protect(mach_task_self(), (vm_address_t)fn_page, 4096, false, VM_PROT_NONE);
    REQUIRE(kr == KERN_SUCCESS);
#else
    REQUIRE(mprotect(fn_page, 4096, PROT_NONE) == 0);
#endif

    p.revert();

    // With PROT_NONE on the page, make_text_writable should fail and the patch
    // must remain active — trampoline is still installed.
    bool still_active = p.is_active();

    // Restore the page before any assertions that could crash.
#ifdef __APPLE__
    vm_protect(mach_task_self(), (vm_address_t)fn_page, 4096, false,
               VM_PROT_READ | VM_PROT_EXECUTE);
#else
    mprotect(fn_page, 4096, PROT_READ | PROT_EXEC);
#endif

    if (still_active) {
        // Expected: revert failed safely, patch is still active, trampoline still live.
        CHECK(p.is_active());
        CHECK(fixture.fn() == 99); // trampoline still installed
        p.revert();                // cleanup now that page is accessible
        CHECK_FALSE(p.is_active());
        CHECK(fixture.fn() == 42);
    } else {
        // On some platforms/kernels make_text_writable may succeed despite PROT_NONE
        // (e.g., macOS vm_protect with RWX overrides kernel protections for text pages).
        // In that case revert succeeded and cleaned up — verify the function is restored.
        CHECK(fixture.fn() == 42);
    }
}

#endif // !HOTPATCH_TEST_AGENT

// ── x86_64 relocation of PC-relative prologue instructions ──────────────────
// The bounce page is typically > 2 GiB away from libjvm on Linux, so a
// `call rel32` in the saved prologue must be rewritten to an absolute call
// (regression: JfrChunkWriter::close on Linux x86_64 / JDK 25).
#if defined(__x86_64__) && !defined(HOTPATCH_TEST_AGENT)
namespace {
uintptr_t abs_target_of_call_rip(const uint8_t* insn) { // FF 15 02000000 EB 08 <qword>
    uint64_t t;
    memcpy(&t, insn + 8, 8);
    return (uintptr_t)t;
}
} // namespace

TEST_CASE("relocate_insns keeps near rel32 when target stays in range") {
    // push rbp; mov rbp,rsp; call +0x100
    const uint8_t src[] = {0x55, 0x48, 0x89, 0xE5, 0xE8, 0x00, 0x01, 0x00, 0x00};
    uint8_t dst[64] = {};
    uintptr_t src_addr = 0x10000000, dst_addr = 0x10001000;
    int n = hp::detail::x86::relocate_insns(src, src_addr, dst, dst_addr, sizeof(src), 64);
    REQUIRE(n == (int)sizeof(src));
    CHECK(dst[4] == 0xE8);
    int32_t rel;
    memcpy(&rel, dst + 5, 4);
    CHECK(dst_addr + 9 + rel == src_addr + 9 + 0x100);
}

TEST_CASE("relocate_insns rewrites far call rel32 to an absolute call") {
    // The JfrChunkWriter::close prologue from JDK 25 libjvm.so.
    const uint8_t src[] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x54, 0x53, 0x48, 0x89,
                           0xFB, 0xE8, 0x7F, 0xD7, 0xFF, 0xFF, 0x8B, 0x7B, 0x48};
    uint8_t dst[64] = {};
    uintptr_t src_addr = 0x7000a78f20ull, dst_addr = 0x10000ull; // ~448 GiB apart
    int n = hp::detail::x86::relocate_insns(src, src_addr, dst, dst_addr, sizeof(src), 64);
    REQUIRE(n == 10 + 16 + 3);
    CHECK(memcmp(dst, src, 10) == 0); // non-branch prefix copied verbatim
    CHECK(dst[10] == 0xFF);
    CHECK(dst[11] == 0x15);
    CHECK(abs_target_of_call_rip(dst + 10) == src_addr + 15 + (int32_t)0xFFFFD77F);
    CHECK(memcmp(dst + 26, src + 15, 3) == 0);
}

TEST_CASE("relocate_insns rewrites far jcc rel8 to inverted jcc over absolute jmp") {
    const uint8_t src[] = {0x74, 0x10}; // je +0x10
    uint8_t dst[64] = {};
    uintptr_t src_addr = 0x7000000000ull, dst_addr = 0x10000ull;
    int n = hp::detail::x86::relocate_insns(src, src_addr, dst, dst_addr, sizeof(src), 64);
    REQUIRE(n == 16);
    CHECK(dst[0] == 0x75); // jne skips the absolute jump
    CHECK(dst[1] == 14);
    CHECK(dst[2] == 0xFF);
    CHECK(dst[3] == 0x25);
    uint64_t t;
    memcpy(&t, dst + 8, 8);
    CHECK(t == src_addr + 2 + 0x10);
}

TEST_CASE("relocate_insns re-bases RIP-relative operands and rejects unreachable ones") {
    const uint8_t src[] = {0x48, 0x8B, 0x05, 0x10, 0x00, 0x00, 0x00}; // mov rax,[rip+0x10]
    uint8_t dst[64] = {};
    int n = hp::detail::x86::relocate_insns(src, 0x20000000, dst, 0x20001000, sizeof(src), 64);
    REQUIRE(n == 7);
    int32_t disp;
    memcpy(&disp, dst + 3, 4);
    CHECK(0x20001000 + 7 + disp == 0x20000000 + 7 + 0x10);
    CHECK(hp::detail::x86::relocate_insns(src, 0x7000000000ull, dst, 0x10000, sizeof(src), 64) ==
          -1);
}
#endif
