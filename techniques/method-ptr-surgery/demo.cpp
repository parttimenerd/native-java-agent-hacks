/*
 * method-ptr-surgery — demonstrate intercepting calls by swapping the entry
 * function pointer inside a struct, the pure-C++ analogue of patching
 * _from_interpreted_entry / _i2i_entry in a HotSpot Method*.
 *
 * Technique: a Method struct holds an entry_fn pointer, the same way HotSpot's
 * Method object holds _from_interpreted_entry.  Any caller that goes through
 * the struct's pointer is intercepted when we swap it.  Using std::atomic<>
 * makes the swap safe under concurrent access.
 *
 *   Method struct                   hook_entry()
 *   ┌──────────────────────────┐    ┌──────────────────────────────┐
 *   │  entry_fn ───────────────┼──► │  count call, call original   │
 *   └──────────────────────────┘    └──────────────────────────────┘
 *   (swapped atomically; original
 *    pointer saved for chaining
 *    and reverting)
 */

#include <atomic>
#include <cstdio>

// ── Method struct (pure-C++ analogue of HotSpot Method*) ─────────────────────

using entry_fn_t = int (*)(int arg);

struct Method {
    std::atomic<entry_fn_t> entry_fn;

    explicit Method(entry_fn_t fn) : entry_fn(fn) {}

    // All callers go through here — intercepted once entry_fn is swapped.
    int invoke(int arg) {
        entry_fn_t fn = entry_fn.load(std::memory_order_acquire);
        return fn(arg);
    }
};

// ── Original implementation ───────────────────────────────────────────────────

static int original_impl(int arg) {
    printf("  [original] got arg=%d\n", arg);
    return arg * 2;
}

// ── Hook ──────────────────────────────────────────────────────────────────────

static int g_hook_calls = 0;
static entry_fn_t g_saved_original = nullptr;

static int hook_entry(int arg) {
    ++g_hook_calls;
    printf("  [HOOK] intercepted arg=%d, calling original\n", arg);
    return g_saved_original(arg);
}

// ── Surgery helpers ───────────────────────────────────────────────────────────

static void install_hook(Method& m) {
    // Atomically swap: save old, write hook.
    g_saved_original = m.entry_fn.exchange(hook_entry, std::memory_order_acq_rel);
}

static void revert_hook(Method& m) {
    m.entry_fn.store(g_saved_original, std::memory_order_release);
    g_saved_original = nullptr;
}

// ── Main ──────────────────────────────────────────────────────────────────────

int main() {
    printf("=== method-ptr-surgery demo ===\n");
    printf("Goal: swap the entry pointer inside a Method struct — the C++ analogue of\n");
    printf("      patching HotSpot's _from_interpreted_entry / _i2i_entry.\n\n");

    Method m(original_impl);

    printf("Before surgery:\n");
    int r1 = m.invoke(5);
    printf("  result = %d  (expect 10)\n\n", r1);

    install_hook(m);

    printf("After surgery (hook installed):\n");
    int r2 = m.invoke(7);
    printf("  result = %d  (expect 14)\n", r2);
    int r3 = m.invoke(3);
    printf("  result = %d  (expect 6)\n\n", r3);

    revert_hook(m);

    printf("After revert:\n");
    int r4 = m.invoke(5);
    printf("  result = %d  (expect 10)\n\n", r4);

    bool restored = m.entry_fn.load() == original_impl;
    bool pass = g_hook_calls == 2 && r1 == 10 && r2 == 14 && r3 == 6 && r4 == 10 && restored;
    printf("entry_fn restored to original_impl: %s\n", restored ? "yes" : "NO");
    printf("Hook fired %d time(s) — expected 2: %s\n\n", g_hook_calls, pass ? "PASS" : "FAIL");
    if (!pass) return 1;
    printf("PASS: method-ptr-surgery\n");
    return 0;
}
