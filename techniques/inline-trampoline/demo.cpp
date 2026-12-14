/*
 * inline-trampoline — patch a non-virtual function's machine code in place so
 * every caller is silently redirected to a hook, then revert the patch.
 * Standalone analogue of hp::InlinePatch (no JVM involved).
 *
 *   before:  caller ──► add():  [prologue][body … ret]
 *
 *   after:   caller ──► add():  [JUMP hook_add][body … ret]
 *                                     │              ▲
 *                                     ▼              │ jump back past the patch
 *                       hook_add() ──► bounce stub: [displaced prologue][JUMP add+N]
 *
 * The first N bytes of add() (whole instructions covering the jump) are copied
 * ("displaced") into a separately allocated bounce stub, followed by a jump
 * back to add+N.  Calling the bounce stub therefore runs the original add();
 * that is how the hook calls through to the original logic.
 *
 * Three platform-specific pieces:
 *
 *  1. Jump encoding (per architecture)
 *       x86_64:  movabs rax, <target> ; jmp rax          — 12 bytes
 *       aarch64: ldr x9, #8 ; br x9 ; .quad <target>     — 16 bytes
 *
 *  2. Writing to code pages (per OS)
 *       Linux:  mprotect(RWX) → memcpy → mprotect(RX).  RWX rather than RW
 *               because newer kernels (Ubuntu 26+) refuse to drop PROT_EXEC
 *               from a currently-executable page; asking for RWX makes the
 *               kernel COW-promote the page instead.
 *       macOS:  __TEXT has max-protection R-X, so the first vm_protect(RWX)
 *               fails.  We copy the page into a scratch page, patch the copy,
 *               seal it RX and vm_remap it over the original ("COW remap",
 *               as in hotpatch.h's patch_text_bytes_macos).  The remapped page
 *               has max-protection RWX, so the revert can use vm_protect.
 *
 *  3. Intel CET/IBT (x86_64 Linux; Ubuntu 26+ enables it by default)
 *     Every target of an indirect jmp/call must begin with endbr64:
 *       - hook_add is reached via "jmp rax"; the compiler's default
 *         -fcf-protection gives it an endbr64.
 *       - The bounce stub is reached via an indirect call, so it starts with
 *         an explicit endbr64.
 *       - The jump back lands mid-function in add() (no endbr64), so it must
 *         be a DIRECT jmp rel32.  rel32 reaches only ±2 GB, so the bounce page
 *         is allocated near add().
 */

#include <cstdint>
#include <cstdio>
#include <cstring>

#include <sys/mman.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#endif

// ── Target function ───────────────────────────────────────────────────────────

// noinline + optnone/optimize("O0") keeps a real call and a full stack-frame
// prologue.  The nop sled guarantees the function is longer than the jump we
// write over its start (x86_64 nop = 1 byte, aarch64 nop = 4 bytes).
#ifdef __clang__
static int __attribute__((noinline, optnone)) add(int a, int b) {
#else
static int __attribute__((noinline, optimize("O0"))) add(int a, int b) {
#endif
#if defined(__x86_64__)
    asm volatile("nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop" ::: "memory");
#elif defined(__aarch64__)
    asm volatile("nop;nop;nop;nop" ::: "memory");
#endif
    volatile int r = a + b;
    return r;
}

// ── Per-architecture encoding ─────────────────────────────────────────────────

#if defined(__x86_64__)

static constexpr const char* ARCH = "x86_64";
static constexpr size_t JUMP_SIZE = 12; // movabs rax, imm64 (10) + jmp rax (2)
static constexpr size_t MAX_DISPLACED = 14;

static void write_jump(uint8_t* dst, const void* target) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(target);
    dst[0] = 0x48;
    dst[1] = 0xB8; // movabs rax, imm64
    std::memcpy(dst + 2, &addr, 8);
    dst[10] = 0xFF;
    dst[11] = 0xE0; // jmp rax
}

// Number of bytes to displace: whole instructions covering JUMP_SIZE.
// The O0 prologue is push rbp (1) + mov rbp,rsp (3) + two argument stores
// (3 + 3) = 10 bytes, optionally preceded by endbr64 (4 bytes, emitted by GCC's
// default -fcf-protection).  With endbr64 that is 14 bytes; without it, 10
// prologue bytes + 2 single-byte nops from the sled = 12.
static size_t displaced_size(const uint8_t* fn) {
    static const uint8_t endbr64[] = {0xf3, 0x0f, 0x1e, 0xfa};
    return std::memcmp(fn, endbr64, sizeof endbr64) == 0 ? 14 : 12;
}

// Bounce stub: endbr64 | displaced bytes | jmp rel32 → resume.
// Returns false if `resume` is out of rel32 range.
static bool write_bounce(uint8_t* bounce, const uint8_t* displaced, size_t len,
                         const uint8_t* resume) {
    static const uint8_t endbr64[] = {0xf3, 0x0f, 0x1e, 0xfa};
    std::memcpy(bounce, endbr64, sizeof endbr64);
    std::memcpy(bounce + sizeof endbr64, displaced, len);
    uint8_t* jmp = bounce + sizeof endbr64 + len;
    int64_t delta = resume - (jmp + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) return false;
    int32_t rel = static_cast<int32_t>(delta);
    jmp[0] = 0xE9; // jmp rel32
    std::memcpy(jmp + 1, &rel, 4);
    return true;
}

#elif defined(__aarch64__)

static constexpr const char* ARCH = "aarch64";
static constexpr size_t JUMP_SIZE = 16; // ldr (4) + br (4) + literal (8)
static constexpr size_t MAX_DISPLACED = 16;

static void write_jump(uint8_t* dst, const void* target) {
    uint32_t ldr_x9 = 0x58000049; // ldr x9, [pc, #8]
    uint32_t br_x9 = 0xD61F0120;  // br x9
    uint64_t addr = reinterpret_cast<uint64_t>(target);
    std::memcpy(dst + 0, &ldr_x9, 4);
    std::memcpy(dst + 4, &br_x9, 4);
    std::memcpy(dst + 8, &addr, 8);
}

// Fixed-width ISA: the first four instructions of the O0 frame setup are
// PC-independent (sub sp / stp / str), so they can run from the bounce stub.
static size_t displaced_size(const uint8_t* /*fn*/) {
    return JUMP_SIZE;
}

// Bounce stub: displaced bytes | absolute jump → resume (no range limit).
static bool write_bounce(uint8_t* bounce, const uint8_t* displaced, size_t len,
                         const uint8_t* resume) {
    std::memcpy(bounce, displaced, len);
    write_jump(bounce + len, resume);
    return true;
}

#else
#error "unsupported architecture"
#endif

// ── Per-OS memory helpers ─────────────────────────────────────────────────────

static size_t page_size() {
    return static_cast<size_t>(sysconf(_SC_PAGESIZE));
}

static uintptr_t page_of(const void* p) {
    return reinterpret_cast<uintptr_t>(p) & ~(uintptr_t)(page_size() - 1);
}

static void flush_icache(void* p, size_t len) {
#ifdef __APPLE__
    sys_icache_invalidate(p, len);
#else
    __builtin___clear_cache(static_cast<char*>(p), static_cast<char*>(p) + len);
#endif
}

// Map one RW page exactly at `hint`; false if that address is taken.
static bool map_page_at(uintptr_t hint) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_FIXED_NOREPLACE
    flags |= MAP_FIXED_NOREPLACE; // Linux ≥ 4.17: fail instead of clobbering
#endif
    void* p =
        mmap(reinterpret_cast<void*>(hint), page_size(), PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED) return false;
    if (reinterpret_cast<uintptr_t>(p) != hint) { // hint ignored (macOS / old kernels)
        munmap(p, page_size());
        return false;
    }
    return true;
}

// Allocate one RW page within ±2 GB of `near`, scanning outwards page by page.
// Only x86_64 needs the proximity (rel32 jump back), but it is harmless elsewhere.
static uint8_t* alloc_page_near(const void* near) {
    const uintptr_t ps = page_size();
    const uintptr_t base = page_of(near);
    const uintptr_t max_delta = (uintptr_t{1} << 31) - 2 * ps;
    for (uintptr_t delta = ps; delta < max_delta; delta += ps) {
        if (map_page_at(base + delta)) return reinterpret_cast<uint8_t*>(base + delta);
        if (delta < base && map_page_at(base - delta))
            return reinterpret_cast<uint8_t*>(base - delta);
    }
    return nullptr;
}

// Flip a freshly written page from RW to RX (W^X: never writable + executable).
static bool seal_rx(uint8_t* page) {
    if (mprotect(page, page_size(), PROT_READ | PROT_EXEC) != 0) {
        perror("inline-trampoline: mprotect(bounce, RX)");
        return false;
    }
    flush_icache(page, page_size());
    return true;
}

#ifdef __APPLE__

// Write `len` bytes of code at `dst` (must not cross a page boundary).
static bool write_code(void* dst, const uint8_t* bytes, size_t len) {
    mach_port_t task = mach_task_self();
    vm_address_t page = page_of(dst);
    vm_size_t off = reinterpret_cast<vm_address_t>(dst) - page;
    if (off + len > vm_page_size) {
        fprintf(stderr, "inline-trampoline: patch crosses a page boundary\n");
        return false;
    }

    // Fast path: works once the page has been COW-remapped (i.e. for revert).
    if (vm_protect(task, page, vm_page_size, FALSE,
                   VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE) == KERN_SUCCESS) {
        std::memcpy(dst, bytes, len);
        vm_protect(task, page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
        sys_icache_invalidate(dst, len);
        return true;
    }

    // COW remap: scratch copy → patch → seal RX → remap over the original page.
    vm_address_t scratch = 0;
    if (vm_allocate(task, &scratch, vm_page_size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_allocate(scratch) failed\n");
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(scratch), reinterpret_cast<void*>(page), vm_page_size);
    std::memcpy(reinterpret_cast<void*>(scratch + off), bytes, len);
    if (vm_protect(task, scratch, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE) !=
        KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_protect(scratch, RX) failed\n");
        vm_deallocate(task, scratch, vm_page_size);
        return false;
    }
    vm_prot_t cur = 0, max = 0;
    vm_address_t dest = page;
    kern_return_t kr = vm_remap(task, &dest, vm_page_size, 0, VM_FLAGS_OVERWRITE, task, scratch,
                                TRUE, &cur, &max, VM_INHERIT_NONE);
    vm_deallocate(task, scratch, vm_page_size); // the remapped page holds its own reference
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_remap failed (kr=%d)\n", (int)kr);
        return false;
    }
    sys_icache_invalidate(dst, len);
    return true;
}

#else // Linux

// Write `len` bytes of code at `dst` (may span two pages).
static bool write_code(void* dst, const uint8_t* bytes, size_t len) {
    uint8_t* end = static_cast<uint8_t*>(dst) + len - 1;
    void* first = reinterpret_cast<void*>(page_of(dst));
    size_t span = page_of(end) - page_of(dst) + page_size();
    if (mprotect(first, span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("inline-trampoline: mprotect(code, RWX)");
        return false;
    }
    std::memcpy(dst, bytes, len);
    if (mprotect(first, span, PROT_READ | PROT_EXEC) != 0) {
        perror("inline-trampoline: mprotect(code, RX)");
        return false;
    }
    flush_icache(dst, len);
    return true;
}

#endif

// ── Hook ──────────────────────────────────────────────────────────────────────

using add_fn = int (*)(int, int);

static int g_hook_calls = 0;
static add_fn g_call_original = nullptr; // = the bounce stub

static int hook_add(int a, int b) {
    ++g_hook_calls;
    printf("  [HOOK %s] intercepted add(%d, %d)\n", ARCH, a, b);
    return g_call_original(a, b) + 1000;
}

// ── Install / revert ──────────────────────────────────────────────────────────

static uint8_t g_displaced[MAX_DISPLACED];
static size_t g_displaced_size = 0;
static uint8_t* g_bounce = nullptr;

static void free_bounce() {
    if (g_bounce) munmap(g_bounce, page_size());
    g_bounce = nullptr;
    g_call_original = nullptr;
}

static bool install_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);

    // 1. Save the bytes we are about to displace.
    g_displaced_size = displaced_size(fn);
    std::memcpy(g_displaced, fn, g_displaced_size);

    // 2. Build the bounce stub (RW while writing, then RX).
    g_bounce = alloc_page_near(fn);
    if (!g_bounce) {
        fprintf(stderr, "inline-trampoline: no free page within ±2 GB of add()\n");
        return false;
    }
    if (!write_bounce(g_bounce, g_displaced, g_displaced_size, fn + g_displaced_size) ||
        !seal_rx(g_bounce)) {
        fprintf(stderr, "inline-trampoline: could not build bounce stub\n");
        free_bounce();
        return false;
    }
    g_call_original = reinterpret_cast<add_fn>(g_bounce);

    // 3. Overwrite the start of add() with a jump to the hook.
    uint8_t jump[JUMP_SIZE];
    write_jump(jump, reinterpret_cast<void*>(hook_add));
    if (!write_code(fn, jump, JUMP_SIZE)) {
        free_bounce();
        return false;
    }
    return true;
}

static bool revert_trampoline() {
    // Restore exactly the bytes the jump overwrote, then drop the bounce stub.
    bool ok = write_code(reinterpret_cast<void*>(&add), g_displaced, JUMP_SIZE);
    free_bounce();
    return ok;
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    printf("=== inline-trampoline demo (%s) ===\n", ARCH);
    printf("Goal: overwrite the first bytes of add() with a jump — all callers hit the hook.\n\n");

    // volatile operands stop the compiler from folding or CSE-ing the calls
    // across the patch (it would otherwise reuse the pre-patch result).
    volatile int a = 3, b = 4, c = 10, d = 20;

    int before = add(a, b);
    printf("Before patch:\n  add(3, 4) = %d  (expect 7)\n\n", before);

    if (!install_trampoline()) {
        fprintf(stderr, "FAIL: could not install trampoline\n");
        return 1;
    }

    printf("After patch:\n");
    int r1 = add(a, b);
    printf("  add(3, 4) = %d  (expect 1007)\n", r1);
    int r2 = add(c, d);
    printf("  add(10, 20) = %d  (expect 1030)\n\n", r2);

    if (!revert_trampoline()) {
        fprintf(stderr, "FAIL: could not revert trampoline\n");
        return 1;
    }

    int after = add(a, b);
    printf("After revert:\n  add(3, 4) = %d  (expect 7)\n\n", after);

    bool pass = before == 7 && r1 == 1007 && r2 == 1030 && after == 7 && g_hook_calls == 2;
    printf("Hook fired %d time(s) (expect 2): %s\n\n", g_hook_calls, pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    printf("PASS: inline-trampoline\n");
    return 0;
}
