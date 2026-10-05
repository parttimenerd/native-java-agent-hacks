/*
 * thread_namer: JVMTI agent that patches JavaThread::name() to return a fresh
 * random adjective-noun name on every call.
 *
 * Two interception layers:
 *
 * Layer 1 — C++ vtable patch (JavaThread::name(), slot 22):
 *   Affects JVM-internal diagnostic paths: jstack, JConsole, JVMTI thread
 *   info, JFR, Thread.getAllStackTraces() key iteration.  Per-instance
 *   copy-on-write via hp::InstanceVtablePatch.
 *
 * Layer 2 — Java Thread.name field update via JNI SetObjectField:
 *   Each time a thread is patched, its Java-side name field is also set to a
 *   fresh random name.  This makes Thread.getName() return the random name
 *   at the moment of patching.  Since the C++ name() vtable is also patched,
 *   subsequent calls through JVM diagnostics return a *new* random name each
 *   time, while Thread.getName() returns the name set at patch time (until
 *   the thread is re-patched).
 *
 * Options:
 *   -agentpath:libthread_namer.dylib           — rename all threads
 *   -agentpath:libthread_namer.dylib=main      — rename only "main"
 *   -agentpath:libthread_namer.dylib=quiet     — suppress log output
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"

#include <jvmti.h>
#include <jni.h>
#include <atomic>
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
    "sleepy", "grumpy", "sneaky", "bouncy", "fuzzy", "wobbly", "cranky", "zippy",  "dopey",
    "cheeky", "snarky", "wiggly", "plucky", "jolly", "gloomy", "peppy",  "drowsy", "quirky",
    "spunky", "zesty",  "lanky",  "murky",  "perky", "soggy",  "lumpy",  "floppy", "jumpy",
    "dingy",  "tipsy",  "dizzy",  "noisy",  "rusty", "dusty",  "crusty", "flaky",
};

static const char* k_noun[] = {
    "mongoose", "platypus",  "narwhal",  "capybara",   "axolotl", "quokka",     "pangolin",
    "wombat",   "tapir",     "okapi",    "meerkat",    "manatee", "numbat",     "binturong",
    "fossa",    "kinkajou",  "aye-aye",  "tenrec",     "caiman",  "dugong",     "potoo",
    "kakapo",   "cassowary", "shoebill", "blobfish",   "hagfish", "tardigrade", "mudskipper",
    "degu",     "jerboa",    "viscacha", "coatimundi", "olm",     "tuatara",    "saiga",
};

static constexpr int N_ADJ = sizeof(k_adj) / sizeof(k_adj[0]);
static constexpr int N_NOUN = sizeof(k_noun) / sizeof(k_noun[0]);

static const char* random_name() {
    static thread_local char buf[64];
    int a = rand() % N_ADJ;
    int n = rand() % N_NOUN;
    snprintf(buf, sizeof(buf), "%s-%s", k_adj[a], k_noun[n]);
    return buf;
}

// ---------------------------------------------------------------------------
// Layer 1: per-thread C++ vtable patches
// ---------------------------------------------------------------------------

static std::mutex g_lock;

// Per-thread patch plus a global ref to the Java thread. The ref lets VMDeath
// tell live threads (safe to revert) from dead ones whose ThreadEnd event was
// missed (JVM may have freed the JavaThread already — reverting would write
// into freed memory; GuardMalloc turns that into a SIGSEGV).
struct PatchedThread {
    hp::InstanceVtablePatch* patch;
    jobject jref;
};
static std::unordered_map<uintptr_t, PatchedThread> g_patched;

static const char* replacement_name(void* /*self*/) {
    return random_name();
}

static jvmtiEnv* g_jvmti = nullptr;
static JavaVM* g_vm = nullptr;

// JNI cache for Thread.name field
static jfieldID g_name_field = nullptr;

static void* get_native_thread(JNIEnv* jni, jthread thread) {
    jclass cls = jni->FindClass("java/lang/Thread");
    if (!cls) return nullptr;
    jfieldID fid = jni->GetFieldID(cls, "eetop", "J");
    if (!fid) {
        jni->ExceptionClear();
        return nullptr;
    }
    return (void*)jni->GetLongField(thread, fid);
}

// Update the Java Thread.name field so Thread.getName() returns the random name.
static void set_java_name(JNIEnv* jni, jthread thread, const char* name) {
    if (!g_name_field || !jni || !thread) return;
    jstring jname = jni->NewStringUTF(name);
    if (!jname) return;
    jni->SetObjectField(thread, g_name_field, jname);
    jni->DeleteLocalRef(jname);
}

static void patch_thread(JNIEnv* jni, jthread thread, void* native, const char* java_name) {
    if (!native) return;
    std::lock_guard<std::mutex> lk(g_lock);
    uintptr_t key = (uintptr_t)native;
    if (g_patched.count(key)) return;

    auto* p = new hp::InstanceVtablePatch();
    // libjvm has JavaThread::name() AND JavaThread::name() const — only the const
    // overload is virtual (Thread::name() const). Anchor on "const" to pin it.
    if (!p->apply(native, HP_SLOT_ARGS(JavaThread, name, const), (void*)replacement_name)) {
        delete p;
        HP_ERR("failed to patch thread '%s'", java_name);
        return;
    }
    jobject jref = jni ? jni->NewGlobalRef(thread) : nullptr;
    if (jni && !jref) {
        p->revert();
        delete p;
        return;
    }
    g_patched[key] = {p, jref};

    // Also update the Java-side name field
    const char* rname = random_name();
    set_java_name(jni, thread, rname);

    HP_INFO("patched '%s' → '%s' @ %p", java_name, rname, native);
}

static void unpatch_thread(JNIEnv* jni, void* native) {
    std::lock_guard<std::mutex> lk(g_lock);
    uintptr_t key = (uintptr_t)native;
    auto it = g_patched.find(key);
    if (it == g_patched.end()) return;
    it->second.patch->revert();
    delete it->second.patch;
    if (jni && it->second.jref) jni->DeleteGlobalRef(it->second.jref);
    g_patched.erase(it);
}

// ---------------------------------------------------------------------------
// Agent options
// ---------------------------------------------------------------------------

static char* g_target = nullptr; // nullptr = patch all threads

static bool should_patch(const char* name) {
    if (!g_target) return true;
    return name && strcmp(name, g_target) == 0;
}

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------

static void JNICALL on_thread_start(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread thread) {
    jvmtiThreadInfo info{};
    if (g_jvmti->GetThreadInfo(thread, &info) != JVMTI_ERROR_NONE) return;
    const char* name = info.name ? info.name : "";
    if (should_patch(name)) patch_thread(jni, thread, get_native_thread(jni, thread), name);
    if (info.name) g_jvmti->Deallocate((unsigned char*)info.name);
}

static void JNICALL on_thread_end(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread thread) {
    void* native = get_native_thread(jni, thread);
    if (native) unpatch_thread(jni, native);
}

static void JNICALL on_vm_init(jvmtiEnv* /*jvmti*/, JNIEnv* jni, jthread /*thread*/) {
    // Cache Thread.name field ID
    jclass thread_cls = jni->FindClass("java/lang/Thread");
    if (thread_cls) {
        g_name_field = jni->GetFieldID(thread_cls, "name", "Ljava/lang/String;");
        if (!g_name_field) jni->ExceptionClear();
    }

    // Patch threads already alive at VMInit
    jint count = 0;
    jthread* threads = nullptr;
    if (g_jvmti->GetAllThreads(&count, &threads) == JVMTI_ERROR_NONE) {
        for (jint i = 0; i < count; i++) {
            jvmtiThreadInfo info{};
            g_jvmti->GetThreadInfo(threads[i], &info);
            const char* name = info.name ? info.name : "";
            if (should_patch(name))
                patch_thread(jni, threads[i], get_native_thread(jni, threads[i]), name);
            if (info.name) g_jvmti->Deallocate((unsigned char*)info.name);
        }
        g_jvmti->Deallocate((unsigned char*)threads);
    }
}

static std::atomic<bool> g_cleaned{false};

static void JNICALL on_vm_death(jvmtiEnv* /*jvmti*/, JNIEnv* /*jni*/) {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;

    JNIEnv* jni = nullptr;
    if (g_vm && g_vm->GetEnv((void**)&jni, JNI_VERSION_1_2) != JNI_OK) jni = nullptr;

    size_t reverted = 0, abandoned_dead = 0;
    {
        std::lock_guard<std::mutex> lk(g_lock);
        for (auto& [key, e] : g_patched) {
            // ThreadEnd is not guaranteed to fire for threads exiting during VM
            // shutdown; the JVM may then have freed the JavaThread already.
            // GetThreadInfo/eetop are unreliable liveness probes here (see
            // thread-hider); GetThreadState distinguishes terminated threads.
            bool alive = false;
            if (e.jref) {
                jint tstate = 0;
                if (g_jvmti->GetThreadState((jthread)e.jref, &tstate) == JVMTI_ERROR_NONE)
                    alive = (tstate & JVMTI_THREAD_STATE_TERMINATED) == 0;
            }
            if (alive) {
                e.patch->revert();
                ++reverted;
            } else {
                // Never write the vptr of a possibly-freed JavaThread; abandon
                // disarms the destructor's RAII revert so only our copy is freed.
                e.patch->abandon();
                ++abandoned_dead;
            }
            delete e.patch; // dtor frees the fake vtable copy
            if (jni && e.jref) jni->DeleteGlobalRef(e.jref);
        }
        g_patched.clear();
    }
    HP_INFO(
        "thread-namer: %zu instance vtable(s) restored, %zu dead-thread copie(s) freed on VMDeath",
        reverted, abandoned_dead);
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    g_vm = vm;
    srand((unsigned)time(nullptr));

    // The whole options string is the target thread name — unless it is exactly
    // a log-level keyword. Match those as whole words (not strstr): a target
    // name that merely *contains* "quiet"/"verbose"/"trace" (e.g. "quiet-worker")
    // must still be honoured, not silently dropped.
    if (options && options[0] && !hp::is_log_keyword(options)) g_target = strdup(options);

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) {
        HP_ERR("thread-namer: GetEnv(JVMTI) failed");
        free(g_target);
        g_target = nullptr;
        return JNI_ERR;
    }

    jvmtiEventCallbacks cb{};
    cb.VMInit = on_vm_init;
    cb.VMDeath = on_vm_death;
    cb.ThreadStart = on_thread_start;
    cb.ThreadEnd = on_thread_end;
    if (!hp::setup_events(g_jvmti, "thread-namer", cb,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_THREAD_START,
                           JVMTI_EVENT_THREAD_END}))
        return JNI_ERR;

    HP_INFO("loaded (target=%s)", g_target ? g_target : "ALL");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
    free(g_target);
    g_target = nullptr;
}
