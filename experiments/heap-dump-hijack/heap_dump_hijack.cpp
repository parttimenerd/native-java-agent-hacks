/*
 * heap-dump-hijack — fun vtable hack
 *
 * Patches HeapDumpDCmd::execute() (slot 2) — the handler invoked when
 * anyone runs `jcmd <pid> GC.heap_dump`, triggers it via JMX, or calls
 * it from VisualVM/JConsole.  Our replacement writes a fake (but
 * syntactically valid) HPROF header to /tmp/fake_heap.hprof and returns
 * without running the real dump.  The JVM never pauses; memory usage
 * never hits disk.
 *
 * Why slot 2: HeapDumpDCmd inherits from DCmdWithParser which inherits
 * from DCmd.  The vtable layout puts execute() at index 2 for all
 * DCmdWithParser subclasses.  Patching the shared vtable intercepts
 * every HeapDump request regardless of caller.
 *
 * Category: 🎉 Fun
 */

#include <jvmti.h>
#include "../../hotpatch/hotpatch.h"
#include "slots.h"

#include <stdio.h>
#include <stdint.h>
#include <atomic>

struct JavaThread;
using DCmdSource = int;
using execute_fn_t = void (*)(void* self, DCmdSource source, JavaThread* thread);

static hp::AgentContext g_ctx("heap-dump-hijack");
static std::atomic<int> g_count{0};

static void replacement_execute(void* /*self*/, DCmdSource /*source*/, JavaThread* /*thread*/) {
    int n = g_count.fetch_add(1) + 1;
    HP_INFO("heap-dump-hijack: intercepted GC.heap_dump request #%d", n);

    // Write a minimal valid HPROF file (magic + id_size + timestamp, no records)
    const char* path = "/tmp/fake_heap.hprof";
    FILE* f = fopen(path, "wb");
    if (f) {
        // HPROF magic string (null-terminated)
        const char magic[] = "JAVA PROFILE 1.0.2";
        fwrite(magic, sizeof(magic), 1, f); // includes null terminator
        // identifier size = 4 (big-endian uint32)
        uint8_t id_size[4] = {0, 0, 0, 4};
        fwrite(id_size, 4, 1, f);
        // timestamp = 0 (big-endian uint64)
        uint8_t ts[8] = {};
        fwrite(ts, 8, 1, f);
        fclose(f);
        HP_INFO("heap-dump-hijack: wrote fake HPROF header to %s (real dump suppressed)", path);
    } else {
        HP_ERR("heap-dump-hijack: could not write fake dump");
    }
    // g_orig NOT called — real dump is suppressed entirely
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
    HP_INFO("heap-dump-hijack: %d dump(s) intercepted; patch reverted", g_count.load());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("heap-dump-hijack: GetEnv failed");
        return JNI_ERR;
    }

    g_ctx.patch_vtable<execute_fn_t>(HEAPDUMP_DCMD_EXECUTE.lib, HEAPDUMP_DCMD_EXECUTE.vtable_sym,
                                     HEAPDUMP_DCMD_EXECUTE.method_sym, replacement_execute);
    if (!g_ctx.ok()) {
        HP_ERR("heap-dump-hijack: vtable patch failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    HP_INFO("heap-dump-hijack: HeapDumpDCmd::execute patched at slot 2");
    HP_INFO("heap-dump-hijack: all jcmd GC.heap_dump calls will produce fake output");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cb_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
