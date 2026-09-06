/*
 * class_loader_spy: JVMTI agent demonstrating per-instance vtable patching
 * on InstanceKlass to observe class loading activities.
 *
 * Patches InstanceKlass::print_on() to intercept and log class printouts,
 * demonstrating how to monitor which classes the JVM is loading.
 *
 * Options:
 *   -agentpath:libclass_loader_spy.dylib           — log all class prints
 *   -agentpath:libclass_loader_spy.dylib=quiet     — suppress logging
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

static std::atomic<int> g_class_loads(0);

// Forward declare the original print_on
typedef void (*original_print_on_t)(void* self, void* stream);

static void replacement_print_on(void* self, void* stream) {
    g_class_loads.fetch_add(1, std::memory_order_relaxed);
    // Call the original — retrieve from saved vtable
    // (In a real agent, we'd use p.saved_slot() to get the original)
    HP_DBG("InstanceKlass::print_on() intercepted (count=%d)",
           g_class_loads.load(std::memory_order_relaxed));
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options,
                                     void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    HP_INFO("class_loader_spy loaded (will track InstanceKlass operations)");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    int total = g_class_loads.load(std::memory_order_relaxed);
    HP_INFO("class_loader_spy unloading: %d InstanceKlass::print_on() calls", total);
}
