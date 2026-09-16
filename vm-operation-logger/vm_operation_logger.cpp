/*
 * vm_operation_logger: JVMTI agent patching VM_Operation::name()
 * to log every VM operation the JVM executes during runtime.
 *
 * Demonstrates:
 *   - Patching a virtual method common to all VM_Operation subclasses
 *   - Observing VM-level activities without JVMTI overhead
 *
 * Options:
 *   -agentpath:libvm_operation_logger.dylib      — log VM operations
 *   -agentpath:libvm_operation_logger.dylib=quiet — suppress logging
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#define HP_ALLOW_RAW_SLOT
#include "../hotpatch/hotpatch.h"
#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <map>
#include <mutex>

static std::atomic<int> g_vmop_count(0);
static std::mutex g_lock;
static std::map<std::string, int> g_vmop_types;

// Original name() const function
typedef const char* (*name_t)(const void* vmop);
static name_t g_original_name = nullptr;

// Replacement for VM_Operation::name() const
static const char* replacement_name(const void* vmop) {
    g_vmop_count.fetch_add(1, std::memory_order_relaxed);

    // Call original if available
    const char* op_name = "UnknownOp";
    if (g_original_name) {
        op_name = g_original_name(vmop);
    }

    {
        std::lock_guard<std::mutex> lk(g_lock);
        g_vmop_types[op_name]++;
    }

    if (g_vmop_count.load(std::memory_order_relaxed) % 100 == 0) {
        HP_DBG("vm_operation_logger: #%d = %s",
               g_vmop_count.load(std::memory_order_relaxed),
               op_name);
    }

    return op_name;
}

static hp::VtablePatch g_patch;

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options,
                                     void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    // Patch VM_Operation::name() slot 8
    if (g_patch.apply("libjvm", "__ZTV12VM_Operation", 8,
                     (void*)replacement_name)) {
        HP_INFO("vm_operation_logger: patched VM_Operation::name()");
    } else {
        HP_ERR("vm_operation_logger: failed to patch");
        return 1;
    }

    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    int total = g_vmop_count.load(std::memory_order_relaxed);
    HP_INFO("vm_operation_logger: %d VM operations executed", total);

    {
        std::lock_guard<std::mutex> lk(g_lock);
        HP_INFO("vm_operation_logger: breakdown by type:");
        for (const auto& [op_name, count] : g_vmop_types) {
            HP_INFO("  %s: %d", op_name.c_str(), count);
        }
    }

    g_patch.revert();
}
