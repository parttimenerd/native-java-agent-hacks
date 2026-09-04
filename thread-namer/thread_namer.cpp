/*
 * thread_namer: JVMTI agent that patches JavaThread::name() to return a fresh
 * random adjective-noun name on every call.
 *
 * Effect: every tool that reads thread names (jstack, JConsole, VisualVM,
 * Thread.getAllStackTraces(), JFR) sees a different random name each time it
 * asks.  The actual Java Thread.getName() is unaffected — that reads a field
 * on the Java object, not this virtual method.  Only the JVM-internal C++
 * name() path (used by diagnostic output) is redirected.
 *
 * Technique: per-instance vtable swap on every JavaThread object.
 *   • JavaThread::name() is at vtable slot 22 on SapMachine 25 aarch64.
 *   • hp::InstanceVtablePatch makes a private malloc'd copy of the vtable,
 *     patches slot 22, and atomically swaps the vptr in the target thread.
 *   • The replacement returns a pointer to a static thread-local buffer
 *     (valid for the duration of the call; callers copy it immediately).
 *
 * Options:
 *   -agentpath:libthread_namer.dylib           — rename all threads
 *   -agentpath:libthread_namer.dylib=main      — rename only "main"
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"

#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <string>
#include <mutex>
#include <unordered_map>

// ---------------------------------------------------------------------------
// Random name generator
// ---------------------------------------------------------------------------

static const char* k_adj[] = {
    "sleepy", "grumpy", "sneaky", "bouncy", "fuzzy", "wobbly", "cranky",
    "zippy", "dopey", "cheeky", "snarky", "wiggly", "plucky", "jolly",
    "gloomy", "peppy", "drowsy", "quirky", "spunky", "zesty", "lanky",
    "murky", "perky", "soggy", "lumpy", "floppy", "jumpy", "dingy",
    "tipsy", "dizzy", "noisy", "rusty", "dusty", "crusty", "flaky",
};

static const char* k_noun[] = {
    "mongoose", "platypus", "narwhal", "capybara", "axolotl", "quokka",
    "pangolin", "wombat", "tapir", "okapi", "meerkat", "manatee",
    "numbat", "binturong", "fossa", "kinkajou", "aye-aye", "tenrec",
    "caiman", "dugong", "potoo", "kakapo", "cassowary", "shoebill",
    "blobfish", "hagfish", "tardigrade", "mudskipper", "degu", "jerboa",
    "viscacha", "coatimundi", "olm", "tuatara", "saiga",
};

static constexpr int N_ADJ  = sizeof(k_adj)  / sizeof(k_adj[0]);
static constexpr int N_NOUN = sizeof(k_noun) / sizeof(k_noun[0]);

// Returns a random "adjective-noun" string into a thread-local buffer.
// Safe to call from any thread; callers must copy before the next call.
static const char* random_name() {
    static thread_local char buf[64];
    int a = rand() % N_ADJ;
    int n = rand() % N_NOUN;
    snprintf(buf, sizeof(buf), "%s-%s", k_adj[a], k_noun[n]);
    return buf;
}

// ---------------------------------------------------------------------------
// Per-thread vtable patches
// ---------------------------------------------------------------------------

static std::mutex g_lock;
static std::unordered_map<uintptr_t, hp::InstanceVtablePatch*> g_patched;

static constexpr int JAVATHREAD_VTABLE_SLOTS = 35;
static constexpr int SLOT_NAME = 22;  // JavaThread::name() — SapMachine 25 aarch64

// Replacement for JavaThread::name(): return fresh random name every call.
static const char* replacement_name(void* /*self*/) {
    return random_name();
}

// ---------------------------------------------------------------------------
// JVMTI helpers
// ---------------------------------------------------------------------------

static jvmtiEnv* g_jvmti = nullptr;

static void* get_native_thread(JNIEnv* jni, jthread thread) {
    jclass cls = jni->FindClass("java/lang/Thread");
    if (!cls) return nullptr;
    jfieldID fid = jni->GetFieldID(cls, "eetop", "J");
    if (!fid) { jni->ExceptionClear(); return nullptr; }
    return (void*)jni->GetLongField(thread, fid);
}

static void patch_thread(void* native, const char* java_name) {
    if (!native) return;
    std::lock_guard<std::mutex> lk(g_lock);
    uintptr_t key = (uintptr_t)native;
    if (g_patched.count(key)) return;

    auto* p = new hp::InstanceVtablePatch();
    if (!p->apply(native, SLOT_NAME, (void*)replacement_name,
                  JAVATHREAD_VTABLE_SLOTS)) {
        delete p;
        fprintf(stderr, "thread_namer: failed to patch thread '%s'\n", java_name);
        return;
    }
    g_patched[key] = p;
    fprintf(stderr, "thread_namer: patched '%s' @ %p\n", java_name, native);
}

static void unpatch_thread(void* native) {
    std::lock_guard<std::mutex> lk(g_lock);
    uintptr_t key = (uintptr_t)native;
    auto it = g_patched.find(key);
    if (it == g_patched.end()) return;
    it->second->revert();
    delete it->second;
    g_patched.erase(it);
}

// ---------------------------------------------------------------------------
// Agent options
// ---------------------------------------------------------------------------

static char* g_target = nullptr;  // nullptr = patch all threads

static bool should_patch(const char* name) {
    if (!g_target) return true;
    return name && strcmp(name, g_target) == 0;
}

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------

static void JNICALL on_thread_start(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                     jthread thread) {
    jvmtiThreadInfo info{};
    g_jvmti->GetThreadInfo(thread, &info);
    const char* name = info.name ? info.name : "";
    if (should_patch(name))
        patch_thread(get_native_thread(jni, thread), name);
    if (info.name) g_jvmti->Deallocate((unsigned char*)info.name);
}

static void JNICALL on_thread_end(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                   jthread thread) {
    void* native = get_native_thread(jni, thread);
    if (native) unpatch_thread(native);
}

static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* jni,
                                jthread /*thread*/) {
    // Patch threads already alive at VMInit (the main thread and any
    // early-started system threads).
    jint count = 0;
    jthread* threads = nullptr;
    if (g_jvmti->GetAllThreads(&count, &threads) == JVMTI_ERROR_NONE) {
        for (jint i = 0; i < count; i++) {
            jvmtiThreadInfo info{};
            g_jvmti->GetThreadInfo(threads[i], &info);
            const char* name = info.name ? info.name : "";
            if (should_patch(name))
                patch_thread(get_native_thread(jni, threads[i]), name);
            if (info.name) g_jvmti->Deallocate((unsigned char*)info.name);
        }
        g_jvmti->Deallocate((unsigned char*)threads);
    }
}

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    std::lock_guard<std::mutex> lk(g_lock);
    for (auto& [key, p] : g_patched) { p->revert(); delete p; }
    g_patched.clear();
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options,
                                     void* /*reserved*/) {
    srand((unsigned)time(nullptr));

    if (options && options[0])
        g_target = strdup(options);

    vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2);

    jvmtiEventCallbacks cb{};
    cb.VMInit      = on_vm_init;
    cb.VMDeath     = on_vm_death;
    cb.ThreadStart = on_thread_start;
    cb.ThreadEnd   = on_thread_end;
    g_jvmti->SetEventCallbacks(&cb, sizeof(cb));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,       nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH,      nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_THREAD_START,  nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_THREAD_END,    nullptr);

    fprintf(stderr, "thread_namer: loaded (target=%s)\n",
            g_target ? g_target : "ALL");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    free(g_target);
}
