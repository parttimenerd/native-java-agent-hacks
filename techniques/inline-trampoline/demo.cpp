/*
 * inline-trampoline — demonstrate patching a non-virtual function's machine
 * code in place so all callers are silently redirected.
 *
 * Technique: overwrite the first bytes of the target function with a 12-byte
 * "movabs rax, <addr> ; jmp rax" sequence that jumps to a hook.  The hook
 * saves a copy of the displaced bytes, calls the original logic via a bounce
 * stub if needed, then returns its own result.
 *
 * Layout on x86_64:
 *
 *   original add():                   hook_add():
 *   ┌─────────────────────┐           ┌───────────────────────────────┐
 *   │  48 B8 <hook_addr>  │  ──────►  │  record call, compute result  │
 *   │  FF E0  (jmp rax)   │           │  return result + 1000         │
 *   │  ...rest of add...  │           └───────────────────────────────┘
 *   └─────────────────────┘
 *
 * On aarch64 (macOS): inline patching of system-mapped code is blocked by PPL
 * (Page Protection Layer).  We demonstrate the same logical concept using a
 * function-pointer swap instead — same observable behaviour, different mechanism.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

// ── Target function ───────────────────────────────────────────────────────────

// Marked noinline so the compiler gives it a real function body to patch.
static int __attribute__((noinline)) add(int a, int b) {
    return a + b;
}

// ── Hook ──────────────────────────────────────────────────────────────────────

static int g_hook_calls = 0;

#if defined(__x86_64__)

// ── x86_64: true inline trampoline ───────────────────────────────────────────

static constexpr int TRAMPOLINE_SIZE = 12; // movabs rax (10) + jmp rax (2)

// Saved displaced bytes and their count.
static uint8_t g_displaced[TRAMPOLINE_SIZE];
static uint8_t* g_bounce = nullptr; // mmap'd page holding: displaced + jmp back

using add_fn = int (*)(int, int);
static add_fn g_original_via_bounce = nullptr;

static int hook_add(int a, int b) {
    ++g_hook_calls;
    printf("  [HOOK x86_64] intercepted add(%d, %d)\n", a, b);
    int real = g_original_via_bounce(a, b);
    return real + 1000;
}

// Write a movabs rax + jmp rax trampoline at dst pointing to target.
static void write_trampoline(uint8_t* dst, void* target) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(target);
    dst[0] = 0x48;
    dst[1] = 0xB8; // movabs rax, imm64
    std::memcpy(dst + 2, &addr, 8);
    dst[10] = 0xFF;
    dst[11] = 0xE0; // jmp rax
}

static bool install_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);

    // Allocate a bounce stub page.
    long page_size = sysconf(_SC_PAGESIZE);
    g_bounce = reinterpret_cast<uint8_t*>(mmap(nullptr, (size_t)page_size,
                                               PROT_READ | PROT_WRITE | PROT_EXEC,
                                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (g_bounce == MAP_FAILED) {
        perror("mmap bounce");
        return false;
    }

    // Copy displaced bytes to bounce stub.
    std::memcpy(g_displaced, fn, TRAMPOLINE_SIZE);
    std::memcpy(g_bounce, g_displaced, TRAMPOLINE_SIZE);

    // Append a jump-back trampoline in the bounce stub (after displaced bytes).
    write_trampoline(g_bounce + TRAMPOLINE_SIZE, fn + TRAMPOLINE_SIZE);
    g_original_via_bounce = reinterpret_cast<add_fn>(g_bounce);

    // Make the original function's page writable.
    uintptr_t page = reinterpret_cast<uintptr_t>(fn) & ~(uintptr_t)(page_size - 1);
    if (mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("mprotect");
        return false;
    }

    // Write the hook trampoline into the original function.
    write_trampoline(fn, reinterpret_cast<void*>(hook_add));

    // Restore to rx.
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2, PROT_READ | PROT_EXEC);
    return true;
}

static void revert_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = reinterpret_cast<uintptr_t>(fn) & ~(uintptr_t)(page_size - 1);
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2,
             PROT_READ | PROT_WRITE | PROT_EXEC);
    std::memcpy(fn, g_displaced, TRAMPOLINE_SIZE);
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2, PROT_READ | PROT_EXEC);
    if (g_bounce) {
        munmap(g_bounce, (size_t)page_size);
        g_bounce = nullptr;
    }
}

#else // aarch64 or other: function-pointer swap demo

// ── aarch64 / other: function-pointer swap (concept demo) ────────────────────
//
// PPL on Apple Silicon blocks in-place patching of code pages not owned by the
// process.  Instead we show the same observable result using an indirection
// pointer — the same idea, just the "patch" is a pointer in data rather than
// bytes in code.

using add_fn = int (*)(int, int);
static add_fn g_add_ptr = &add;

static int hook_add_impl(int a, int b) {
    ++g_hook_calls;
    printf("  [HOOK ptr-swap] intercepted add(%d, %d)\n", a, b);
    return a + b + 1000;
}

static bool install_trampoline() {
    g_add_ptr = hook_add_impl;
    printf("  (aarch64: using function-pointer swap instead of in-place patch)\n");
    return true;
}

static void revert_trampoline() {
    g_add_ptr = &add;
}

// On aarch64 the caller uses g_add_ptr instead of calling add() directly to
// simulate what a patched caller would see.
#define add(a, b) g_add_ptr((a), (b))

#endif // arch

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    printf("=== inline-trampoline demo ===\n\n");

    printf("Before patch:\n");
    printf("  add(3, 4) = %d  (expect 7)\n\n", add(3, 4));

    if (!install_trampoline()) {
        fprintf(stderr, "FAIL: could not install trampoline\n");
        return 1;
    }

    printf("After patch:\n");
    // Use volatile inputs to prevent the compiler from CSE-ing the add(3,4)
    // call above with the one below: without volatility, -O1 computes add(3,4)
    // once before the patch and reuses the result here.
    volatile int va = 3, vb = 4;
    int r1 = add(va, vb);
    printf("  add(3, 4) = %d  (expect 1007)\n\n", r1);

    int r2 = add(10, 20);
    printf("  add(10, 20) = %d  (expect 1030)\n\n", r2);

    revert_trampoline();

    printf("After revert:\n");
    printf("  add(3, 4) = %d  (expect 7)\n\n", add(3, 4));

    bool pass = (g_hook_calls == 2) && (r1 == 1007) && (r2 == 1030);
    printf("Hook fired %d time(s), r1=%d, r2=%d — %s\n\n", g_hook_calls, r1, r2,
           pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    printf("PASS: inline-trampoline\n");
    return 0;
}
