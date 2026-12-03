/*
 * inline-trampoline — demonstrate patching a non-virtual function's machine
 * code in place so all callers are silently redirected.
 *
 * Technique: overwrite the first bytes of the target function with a trampoline
 * that jumps to a hook.  The hook saves a copy of the displaced bytes, calls
 * the original logic via a bounce stub, then returns its own result.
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
 * On aarch64 macOS (Apple Silicon):
 *
 *   The naive mprotect approach fails — __TEXT pages have maximum protection
 *   R-X, so vm_protect(RWX) returns KERN_INVALID_ARGUMENT.  Instead we use a
 *   COW-remap (copy-on-write) approach matching hotpatch.h's
 *   patch_text_bytes_macos():
 *
 *     1. vm_allocate a fresh RW page as a scratch buffer
 *     2. Copy the original code page into it
 *     3. Apply the trampoline bytes to the scratch copy
 *     4. vm_protect(RX) the scratch copy
 *     5. vm_remap(OVERWRITE) it back over the original page address
 *
 *   After the remap the page at the original address contains our patch.
 *   Crucially, the remapped page carries max-protection RWX, so a subsequent
 *   revert can write it with ordinary vm_protect(RWX) + memcpy.
 *
 *   AArch64 trampoline (16 bytes):
 *     ldr x9, [pc, +8]   ; load target from literal pool (8 bytes below)
 *     br  x9             ; jump to hook
 *     .quad  <hook_addr> ; literal pool
 *
 * On Linux (x86_64 and aarch64):
 *
 *   W^X-enforcing kernels (Ubuntu 26+) reject mmap/mprotect with both
 *   PROT_WRITE and PROT_EXEC set simultaneously.  We use separate transitions:
 *     1. Bounce stub: map RW, write, then mprotect RX (never W+X).
 *     2. Function page: mprotect RW (not X), write, then mprotect RX (not W).
 *
 *   CET/IBT (Intel Control-flow Enforcement Technology): Ubuntu 26+ enforces
 *   IBT by default.  Every indirect-call/jump TARGET must carry endbr64.
 *   This affects two locations:
 *     a. hook_add — the trampoline in add() does "jmp rax" to hook_add, so
 *        hook_add must have endbr64.  GCC adds it automatically when compiled
 *        with the default -fcf-protection=full; we do NOT use -fcf-protection=none.
 *     b. The jmp-back from the bounce stub lands at add+TRAMPOLINE_SIZE (middle
 *        of a function, no endbr64).  An indirect "jmp rax" there would fault.
 *        We use a DIRECT relative jmp (e9 <rel32>) instead — direct branches
 *        bypass IBT entirely.  To keep the offset within int32_t range the bounce
 *        page is allocated within ±2 GB of add() via a nearest-page scan using
 *        MAP_FIXED_NOREPLACE (PIE binaries load above 4 GB on Ubuntu 26+, so
 *        MAP_32BIT does not help).
 *   The bounce stub also carries a leading endbr64 so that the indirect "call"
 *   from hook_add via g_original_via_bounce is IBT-safe.
 */

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <mach/mach.h>
#include <libkern/OSCacheControl.h>
#endif

// ── Target function ───────────────────────────────────────────────────────────

// noinline + optnone/optimize("O0") keeps the compiler from shrinking this
// below TRAMPOLINE_SIZE bytes.  The asm nop sled gives a hard lower bound:
// each x86_64 nop is 1 byte; 16 nops guarantee ≥ 16 bytes regardless of
// compiler version.  On aarch64 each nop is 4 bytes; 4 nops = 16 bytes.
// NOLINTNEXTLINE(clang-diagnostic-unknown-attributes)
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

// ── Hook ──────────────────────────────────────────────────────────────────────

static int g_hook_calls = 0;

#if defined(__x86_64__)

// ── x86_64: true inline trampoline ───────────────────────────────────────────

// GCC with -fcf-protection=full prepends endbr64 (4 bytes) to every function.
// The prologue that follows is: push rbp (1) + mov rbp,rsp (3) + two parameter
// stores at [rbp-20] and [rbp-24] (3 bytes each) = 10 bytes.  Total with endbr64:
// 14 bytes of complete instructions.  The movabs+jmp trampoline is only 12 bytes,
// so we write it at fn+0 through fn+11 and displace all 14 leading bytes to the
// bounce stub so the bounce can re-execute them and jump back to fn+14.
static constexpr int TRAMPOLINE_SIZE = 12; // movabs rax (10) + jmp rax (2) written at fn+0
static constexpr int DISPLACED_SIZE = 14;  // complete instructions covering fn+0..fn+13

// Bounce stub layout (IBT-safe, W^X-safe):
//   [0..3]:    endbr64 (f3 0f 1e fa)       — IBT landing pad for indirect call
//   [4..17]:   14 displaced bytes from add() — original function prologue (complete)
//   [18..22]:  jmp <rel32>                   — direct jump back to add+14 (bypasses IBT)
//   Total: 23 bytes.
static constexpr int ENDBR64_SIZE = 4;
static constexpr int RELJMP_SIZE = 5;
static constexpr int BOUNCE_SIZE = ENDBR64_SIZE + DISPLACED_SIZE + RELJMP_SIZE;

static uint8_t g_displaced[DISPLACED_SIZE];
static uint8_t* g_bounce = nullptr;

using add_fn = int (*)(int, int);
static add_fn g_original_via_bounce = nullptr;

static int hook_add(int a, int b) {
    fprintf(stderr, "DBG hook_add entered a=%d b=%d\n", a, b);
    ++g_hook_calls;
    printf("  [HOOK x86_64] intercepted add(%d, %d)\n", a, b);
    fprintf(stderr, "DBG hook_add calling bounce=%p\n", (void*)g_original_via_bounce);
    int real = g_original_via_bounce(a, b);
    fprintf(stderr, "DBG hook_add bounce returned %d\n", real);
    return real + 1000;
}

// Write a movabs rax + jmp rax trampoline at dst pointing to target.
// Used to overwrite the first bytes of add() with a jump to hook_add.
// (Indirect jmp is fine here: hook_add has endbr64 from default -fcf-protection.)
static void write_trampoline(uint8_t* dst, void* target) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(target);
    dst[0] = 0x48;
    dst[1] = 0xB8; // movabs rax, imm64
    std::memcpy(dst + 2, &addr, 8);
    dst[10] = 0xFF;
    dst[11] = 0xE0; // jmp rax
}

// Write an IBT-safe bounce stub at g_bounce[0..BOUNCE_SIZE-1].
// Layout: endbr64 | DISPLACED_SIZE displaced bytes | jmp rel32 back to add+DISPLACED_SIZE.
// Using a direct (relative) jmp bypasses IBT so we can land in the middle of add().
// The bounce page must be allocated within ±2 GB of add() (see alloc_near).
static void write_bounce_stub(uint8_t* bounce, const uint8_t* displaced, uint8_t* fn_resume) {
    // endbr64 — required IBT landing pad for the indirect call from hook_add.
    static const uint8_t endbr64[] = {0xf3, 0x0f, 0x1e, 0xfa};
    std::memcpy(bounce, endbr64, ENDBR64_SIZE);
    // Displaced original bytes.
    std::memcpy(bounce + ENDBR64_SIZE, displaced, DISPLACED_SIZE);
    // Direct relative jmp back to add+DISPLACED_SIZE (bypasses IBT).
    uint8_t* jmp_insn = bounce + ENDBR64_SIZE + DISPLACED_SIZE;
    int64_t delta = fn_resume - (jmp_insn + RELJMP_SIZE);
    if (delta < INT32_MIN || delta > INT32_MAX) {
        fprintf(stderr,
                "inline-trampoline: bounce stub too far from add() — increase MAP_32BIT range\n");
        return;
    }
    int32_t rel = static_cast<int32_t>(delta);
    jmp_insn[0] = 0xe9; // jmp rel32
    std::memcpy(jmp_insn + 1, &rel, 4);
}

// Find a free page within ±2 GB of `near` using MAP_FIXED_NOREPLACE.
// Scans outward in page_size steps from `near` until one sticks.
// Returns MAP_FAILED if none found within the 2 GB window.
static uint8_t* alloc_near(uint8_t* near, long page_size) {
    static constexpr int64_t MAX_DELTA = (int64_t)1 << 31; // 2 GB
    for (int64_t delta = page_size; delta < MAX_DELTA; delta += page_size) {
        for (int sign = -1; sign <= 1; sign += 2) {
            uintptr_t hint = (uintptr_t)near + (uintptr_t)(delta * sign);
            hint &= ~(uintptr_t)(page_size - 1); // page-align
            void* p = mmap(reinterpret_cast<void*>(hint), (size_t)page_size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != MAP_FAILED) return reinterpret_cast<uint8_t*>(p);
        }
    }
    return reinterpret_cast<uint8_t*>(MAP_FAILED);
}

static bool install_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);
    long page_size = sysconf(_SC_PAGESIZE);

    // Allocate bounce stub page RW first (W^X safe), flip to RX after writing.
    // Must be within ±2 GB of add() so the direct rel32 jmp-back fits.
    g_bounce = alloc_near(fn, page_size);
    if (g_bounce == reinterpret_cast<uint8_t*>(MAP_FAILED)) {
        fprintf(stderr, "inline-trampoline: could not find a free page near add()\n");
        return false;
    }

    // Build the IBT-safe bounce stub.
    std::memcpy(g_displaced, fn, DISPLACED_SIZE);
    fprintf(stderr, "DBG add=%p first%d=", (void*)fn, DISPLACED_SIZE);
    for (int i = 0; i < DISPLACED_SIZE; ++i)
        fprintf(stderr, "%02x ", g_displaced[i]);
    fprintf(stderr, "\n");
    write_bounce_stub(g_bounce, g_displaced, fn + DISPLACED_SIZE);
    fprintf(stderr, "DBG bounce=%p delta=%td bounce_bytes=", (void*)g_bounce,
            (fn + DISPLACED_SIZE) - (g_bounce + ENDBR64_SIZE + DISPLACED_SIZE + RELJMP_SIZE));
    for (int i = 0; i < BOUNCE_SIZE; ++i)
        fprintf(stderr, "%02x ", g_bounce[i]);
    fprintf(stderr, "\n");

    // Flip bounce to RX (write phase done; never W+X).
    if (mprotect(g_bounce, (size_t)page_size, PROT_READ | PROT_EXEC) != 0) {
        perror("mprotect bounce RX");
        return false;
    }
    fprintf(stderr, "DBG mprotect bounce RX ok\n");
    // g_original_via_bounce points to g_bounce[0] which starts with endbr64 (a NOP),
    // then the displaced bytes of add(). Calling it executes the original function body
    // then jumps back to add()+DISPLACED_SIZE to resume normally.
    g_original_via_bounce = reinterpret_cast<add_fn>(g_bounce);

    // Make the function page writable. On Linux the text section is r-xp; a
    // plain PROT_WRITE (without PROT_EXEC) triggers SIGSEGV on kernels with
    // strict W^X enforcement (Ubuntu 26+).  Using PROT_READ|PROT_WRITE|PROT_EXEC
    // succeeds because mprotect on an existing file-backed mapping does COW.
    uintptr_t page = reinterpret_cast<uintptr_t>(fn) & ~(uintptr_t)(page_size - 1);
    fprintf(stderr, "DBG fn_page=%p page_size=%ld\n", (void*)page, page_size);
    int r = mprotect(reinterpret_cast<void*>(page), (size_t)page_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC);
    fprintf(stderr, "DBG mprotect fn RWX returned %d errno=%d\n", r, errno);
    if (r != 0) {
        perror("mprotect fn RWX");
        return false;
    }
    fprintf(stderr, "DBG mprotect fn RWX ok\n");

    // Write the hook trampoline.
    write_trampoline(fn, reinterpret_cast<void*>(hook_add));
    uint8_t* hook = reinterpret_cast<uint8_t*>(hook_add);
    fprintf(stderr, "DBG wrote trampoline fn=%p hook=%p hook_first4=%02x %02x %02x %02x\n",
            (void*)fn, (void*)hook, hook[0], hook[1], hook[2], hook[3]);

    // Restore to RX.
    int r2 = mprotect(reinterpret_cast<void*>(page), (size_t)page_size, PROT_READ | PROT_EXEC);
    fprintf(stderr, "DBG mprotect fn RX returned %d errno=%d\n", r2, errno);
    if (r2 != 0) {
        perror("mprotect fn RX");
        return false;
    }
    fprintf(stderr, "DBG mprotect fn RX ok — returning true\n");
    return true;
}

static void revert_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = reinterpret_cast<uintptr_t>(fn) & ~(uintptr_t)(page_size - 1);
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size, PROT_READ | PROT_WRITE);
    std::memcpy(fn, g_displaced, DISPLACED_SIZE);
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size, PROT_READ | PROT_EXEC);
    if (g_bounce) {
        munmap(g_bounce, (size_t)page_size);
        g_bounce = nullptr;
    }
}

#elif defined(__aarch64__)

// ── aarch64: true inline trampoline via COW remap (macOS) or mprotect (Linux) ─
//
// AArch64 trampoline: 16 bytes
//   ldr x9, [pc, +8]   ; 0x58000049 — load 8-byte literal 8 bytes ahead
//   br  x9             ; 0xD61F0120 — branch to x9
//   .quad <hook_addr>  ; literal pool (8 bytes)
//
// 16 bytes: 4 (ldr) + 4 (br) + 8 (literal pool).  With optnone the target
// function generates a full frame (sub sp / stp ...) which is ≥ 16 bytes.

static constexpr int TRAMPOLINE_SIZE = 16;

static uint8_t g_displaced[TRAMPOLINE_SIZE];

#ifdef __APPLE__

// Bounce page allocated with vm_allocate (Mach), sealed to RX.
static vm_address_t g_bounce_vm = 0;
using add_fn = int (*)(int, int);
static add_fn g_original_via_bounce = nullptr;

// Write a 16-byte aarch64 trampoline at dst.
static void write_trampoline(uint8_t* dst, void* target) {
    uint32_t ldr_x9 = 0x58000049; // ldr x9, [pc, +8]
    uint32_t br_x9 = 0xD61F0120;  // br x9
    uint64_t addr = reinterpret_cast<uint64_t>(target);
    std::memcpy(dst + 0, &ldr_x9, 4);
    std::memcpy(dst + 4, &br_x9, 4);
    std::memcpy(dst + 8, &addr, 8);
}

// COW-remap patch: write `len` bytes at `fn` on macOS aarch64.
// Mirrors hotpatch.h patch_text_bytes_macos().
static bool cow_patch(void* fn, const uint8_t* bytes, size_t len) {
    mach_port_t task = mach_task_self();
    vm_address_t page = (vm_address_t)fn & ~((vm_address_t)vm_page_size - 1);
    vm_size_t off = (vm_address_t)fn - page;

    // Try the fast path first (works after the first COW remap).
    if (vm_protect(task, page, vm_page_size, FALSE,
                   VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE) == KERN_SUCCESS) {
        std::memcpy(fn, bytes, len);
        sys_icache_invalidate(fn, len);
        vm_protect(task, page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
        return true;
    }

    // COW remap: allocate scratch, copy+edit, flip RX, remap over original.
    vm_address_t scratch = 0;
    if (vm_allocate(task, &scratch, vm_page_size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_allocate scratch failed\n");
        return false;
    }
    std::memcpy((void*)scratch, (void*)page, vm_page_size);
    std::memcpy((void*)(scratch + off), bytes, len);
    if (vm_protect(task, scratch, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE) !=
        KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_protect(RX) on scratch failed\n");
        vm_deallocate(task, scratch, vm_page_size);
        return false;
    }
    vm_prot_t cur = 0, max = 0;
    vm_address_t dest = page;
    kern_return_t kr = vm_remap(task, &dest, vm_page_size, 0, VM_FLAGS_OVERWRITE, task, scratch,
                                TRUE, &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_remap failed (kr=%d)\n", (int)kr);
        vm_deallocate(task, scratch, vm_page_size);
        return false;
    }
    sys_icache_invalidate(fn, len);
    return true;
}

static int hook_add(int a, int b) {
    ++g_hook_calls;
    printf("  [HOOK aarch64] intercepted add(%d, %d)\n", a, b);
    int real = g_original_via_bounce(a, b);
    return real + 1000;
}

static bool install_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);

    // Allocate a bounce stub (Mach vm_allocate gives a RW page; write then flip RX).
    if (vm_allocate(mach_task_self(), &g_bounce_vm, vm_page_size, VM_FLAGS_ANYWHERE) !=
        KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_allocate bounce failed\n");
        return false;
    }

    // Write: displaced instructions + jump-back trampoline (past the patch).
    std::memcpy(g_displaced, fn, TRAMPOLINE_SIZE);
    std::memcpy(reinterpret_cast<void*>(g_bounce_vm), g_displaced, TRAMPOLINE_SIZE);
    write_trampoline(reinterpret_cast<uint8_t*>(g_bounce_vm) + TRAMPOLINE_SIZE,
                     fn + TRAMPOLINE_SIZE);

    // Flip bounce to RX.
    if (vm_protect(mach_task_self(), g_bounce_vm, vm_page_size, FALSE,
                   VM_PROT_READ | VM_PROT_EXECUTE) != KERN_SUCCESS) {
        fprintf(stderr, "inline-trampoline: vm_protect(RX) bounce failed\n");
        return false;
    }
    sys_icache_invalidate(reinterpret_cast<void*>(g_bounce_vm), (size_t)TRAMPOLINE_SIZE * 2);
    g_original_via_bounce = reinterpret_cast<add_fn>(g_bounce_vm);

    // Write the hook trampoline into the original function via COW remap.
    uint8_t tramp[TRAMPOLINE_SIZE];
    write_trampoline(tramp, reinterpret_cast<void*>(hook_add));
    return cow_patch(fn, tramp, TRAMPOLINE_SIZE);
}

static void revert_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);
    // After the first COW remap the page has max-prot RWX; use the fast path.
    cow_patch(fn, g_displaced, TRAMPOLINE_SIZE);
    if (g_bounce_vm) {
        vm_deallocate(mach_task_self(), g_bounce_vm, vm_page_size);
        g_bounce_vm = 0;
    }
}

#else // aarch64 Linux

static uint8_t* g_bounce = nullptr;
using add_fn = int (*)(int, int);
static add_fn g_original_via_bounce = nullptr;

static void write_trampoline(uint8_t* dst, void* target) {
    uint32_t ldr_x9 = 0x58000049;
    uint32_t br_x9 = 0xD61F0120;
    uint64_t addr = reinterpret_cast<uint64_t>(target);
    std::memcpy(dst + 0, &ldr_x9, 4);
    std::memcpy(dst + 4, &br_x9, 4);
    std::memcpy(dst + 8, &addr, 8);
}

static int hook_add(int a, int b) {
    ++g_hook_calls;
    printf("  [HOOK aarch64] intercepted add(%d, %d)\n", a, b);
    int real = g_original_via_bounce(a, b);
    return real + 1000;
}

static bool install_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);
    long page_size = sysconf(_SC_PAGESIZE);

    // Allocate bounce stub as RW; flip to RX after writing (W^X safe).
    g_bounce = reinterpret_cast<uint8_t*>(mmap(nullptr, (size_t)page_size, PROT_READ | PROT_WRITE,
                                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (g_bounce == MAP_FAILED) {
        perror("mmap bounce");
        return false;
    }

    std::memcpy(g_displaced, fn, TRAMPOLINE_SIZE);
    std::memcpy(g_bounce, g_displaced, TRAMPOLINE_SIZE);
    write_trampoline(g_bounce + TRAMPOLINE_SIZE, fn + TRAMPOLINE_SIZE);

    // Flip bounce to RX before it is called.
    if (mprotect(g_bounce, (size_t)page_size, PROT_READ | PROT_EXEC) != 0) {
        perror("mprotect bounce RX");
        return false;
    }
    __builtin___clear_cache(reinterpret_cast<char*>(g_bounce),
                            reinterpret_cast<char*>(g_bounce) + TRAMPOLINE_SIZE * 2);
    g_original_via_bounce = reinterpret_cast<add_fn>(g_bounce);

    // Make the function page W-only (not X — W^X safe), write, flip back to RX.
    uintptr_t page = reinterpret_cast<uintptr_t>(fn) & ~(uintptr_t)(page_size - 1);
    if (mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2, PROT_READ | PROT_WRITE) !=
        0) {
        perror("mprotect fn RW");
        return false;
    }

    uint8_t tramp[TRAMPOLINE_SIZE];
    write_trampoline(tramp, reinterpret_cast<void*>(hook_add));
    std::memcpy(fn, tramp, TRAMPOLINE_SIZE);
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(reinterpret_cast<char*>(fn),
                            reinterpret_cast<char*>(fn) + TRAMPOLINE_SIZE);
    return true;
}

static void revert_trampoline() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(&add);
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = reinterpret_cast<uintptr_t>(fn) & ~(uintptr_t)(page_size - 1);
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2, PROT_READ | PROT_WRITE);
    std::memcpy(fn, g_displaced, TRAMPOLINE_SIZE);
    mprotect(reinterpret_cast<void*>(page), (size_t)page_size * 2, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(reinterpret_cast<char*>(fn),
                            reinterpret_cast<char*>(fn) + TRAMPOLINE_SIZE);
    if (g_bounce) {
        munmap(g_bounce, (size_t)page_size);
        g_bounce = nullptr;
    }
}

#endif // __APPLE__ vs Linux aarch64

#else
#error "unsupported architecture"
#endif // arch

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    fprintf(stderr, "DBG main start\n");
    printf("=== inline-trampoline demo ===\n");
    printf("Goal: overwrite the first bytes of add() with a jump — all callers hit the hook.\n\n");

    printf("Before patch:\n");
    fprintf(stderr, "DBG before add(3,4)\n");
    printf("  add(3, 4) = %d  (expect 7)\n\n", add(3, 4));
    fprintf(stderr, "DBG after add(3,4)\n");

    if (!install_trampoline()) {
        fprintf(stderr, "FAIL: could not install trampoline\n");
        return 1;
    }
    fprintf(stderr, "DBG install_trampoline returned true\n");

    printf("After patch:\n");
    // Use volatile inputs to prevent the compiler from CSE-ing the add(3,4)
    // call above with the one below: without volatility, -O1 computes add(3,4)
    // once before the patch and reuses the result here.
    volatile int va = 3, vb = 4;
    fprintf(stderr, "DBG about to call patched add(va,vb)\n");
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
