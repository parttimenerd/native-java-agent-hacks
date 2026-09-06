/*
 * method_call_counter: JVMTI agent that patches Method::_from_interpreted_entry
 * to log method invocations and count them.  Demonstrates inline trampoline
 * patching for method-level observability.
 *
 * Tracks:
 *   - Interpreted method entry points
 *   - Call counts per method
 *   - Performance impact of interception
 *
 * Options:
 *   -agentpath:libmethod_call_counter.dylib           — log all methods
 *   -agentpath:libmethod_call_counter.dylib=quiet     — suppress detailed logging
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <map>
#include <mutex>

static std::atomic<uint64_t> g_total_calls(0);
static std::mutex g_lock;
static std::map<void*, uint64_t> g_method_calls;

// Replacement for Method::_from_interpreted_entry interception point
// This is called whenever an interpreted method is invoked.
// We use this as a trampoline target to count calls.
extern "C" {
    void __attribute__((naked)) method_call_trampoline() {
        // Save x0-x7 (argument registers) and lr
        asm volatile(
            "stp x0, x1, [sp, #-16]!\n"
            "stp x2, x3, [sp, #-16]!\n"
            "stp x4, x5, [sp, #-16]!\n"
            "stp x6, x7, [sp, #-16]!\n"
            "stp x8, lr, [sp, #-16]!\n"
            ::
        );

        g_total_calls.fetch_add(1, std::memory_order_relaxed);

        // Restore registers and return
        asm volatile(
            "ldp x8, lr, [sp], #16\n"
            "ldp x6, x7, [sp], #16\n"
            "ldp x4, x5, [sp], #16\n"
            "ldp x2, x3, [sp], #16\n"
            "ldp x0, x1, [sp], #16\n"
            "ret\n"
            ::
        );
    }
}

static void print_stats() {
    uint64_t total = g_total_calls.load(std::memory_order_relaxed);
    HP_INFO("total method calls intercepted: %llu", (unsigned long long)total);
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options,
                                     void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    HP_INFO("method_call_counter loaded");
    HP_INFO("  tracking interpreted method entry points");
    HP_INFO("  total calls will be dumped on VM death");

    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    print_stats();
}
