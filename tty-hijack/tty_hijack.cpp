/*
 * tty_hijack: JVMTI agent that intercepts all JVM diagnostic output flowing
 * through the global `tty` stream (defaultStream) and:
 *   • prefixes each write to stderr with a yellow [TTY-HIJACK] tag, and
 *   • appends all intercepted output to a gzip-compressed log file:
 *       tty_hijack_<pid>.log.gz  (written to the working directory on VMDeath)
 *
 * Technique: per-instance vtable swap on the heap-allocated defaultStream object.
 *   1. Resolve the non-exported `_tty` symbol via Mach-O LC_SYMTAB scan.
 *   2. Read the outputStream* it holds.
 *   3. Use hp::InstanceVtablePatch to make a heap copy of the vtable, patch
 *      slot 1 (defaultStream::write), and swap the stream's vptr.
 *   4. The hook buffers every write into a thread-safe in-memory log, calls
 *      through to the original write, and prefixes stderr with a colour tag.
 *   5. On VMDeath, flush the buffer to <cwd>/tty_hijack_<pid>.log.gz.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 *   defaultStream vtable slot 1 = write(const char*, size_t)
 *
 * Agent options (via -agentpath:…=<options>):
 *   logdir=<path>   — directory for the .gz file (default: current working dir)
 *   quiet           — suppress the [TTY-HIJACK] stderr prefix
 */

// hotpatch.h lives one level up
#include "../hotpatch/hotpatch.h"

#include <jvmti.h>
#include <jni.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <pthread.h>
#include <zlib.h>

// ─────────────────────────────────────────────────────────────────────────────
// Configuration
// ─────────────────────────────────────────────────────────────────────────────

// Fixed capture capacity.  The hook runs inside JVM tty writes (hot path,
// possibly with JVM internals locked), so the buffer must NEVER grow in
// append() — a realloc there takes the heap lock behind the VM's back
// (AGENTS.md rule 8).  Overflow is dropped and counted instead.
static constexpr size_t LOG_BUFFER_BYTES = 1024 * 1024; // 1 MB fixed capture

// ─────────────────────────────────────────────────────────────────────────────
// Fixed-capacity capture buffer
// ─────────────────────────────────────────────────────────────────────────────

struct LogBuffer {
    char* data = nullptr;
    size_t size = 0;     // bytes used
    size_t capacity = 0; // fixed after init
    size_t dropped = 0;  // bytes discarded on overflow / after destroy

    bool init(size_t initial) {
        data = (char*)malloc(initial);
        if (!data) return false;
        capacity = initial;
        size = 0;
        dropped = 0;
        return true;
    }

    void append(const char* s, size_t n) {
        if (!data) { // post-destroy: drop silently (must stay callable)
            dropped += n;
            return;
        }
        if (n > capacity - size) {
            dropped += n; // buffer full — drop, never realloc
            return;
        }
        memcpy(data + size, s, n);
        size += n;
    }

    void destroy() {
        free(data);
        data = nullptr;
        size = capacity = 0;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// Global state
// ─────────────────────────────────────────────────────────────────────────────

typedef void (*write_fn_t)(void* self, const char* str, size_t len);

static write_fn_t g_orig_write = nullptr;
static hp::InstanceVtablePatch g_patch;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static LogBuffer g_log;
static char g_logdir[1024] = ".";
static bool g_quiet = false;
static std::atomic<bool> g_cleaned{false};

// ─────────────────────────────────────────────────────────────────────────────
// Hook
// ─────────────────────────────────────────────────────────────────────────────

static void hooked_write(void* self, const char* str, size_t len) {
    pthread_mutex_lock(&g_lock);

    // Buffer the intercepted output for the .gz file
    g_log.append(str, len);

    // Prefix on stderr (unless quiet mode)
    if (!g_quiet) {
        static const char prefix[] = "\033[33m[TTY-HIJACK]\033[0m ";
        ::write(STDERR_FILENO, prefix, sizeof(prefix) - 1);
    }

    // Call through to the original write so JVM output still appears normally
    if (g_orig_write) g_orig_write(self, str, len);

    pthread_mutex_unlock(&g_lock);
}

// ─────────────────────────────────────────────────────────────────────────────
// Install / uninstall
// ─────────────────────────────────────────────────────────────────────────────

static bool install() {
    void* tty_sym = hp::find_symbol("libjvm", hp::syms::tty);
    if (!tty_sym) {
        HP_ERR("_tty not found in libjvm");
        return false;
    }

    void* stream = *(void**)tty_sym;
    if (!stream) {
        HP_ERR("_tty is null (stream not yet initialised)");
        return false;
    }

    void** orig_vptr = *(void***)stream;
    int write_slot =
        hp::find_vtable_slot(HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));
    if (write_slot < 0) {
        HP_ERR("tty-hijack: could not find defaultStream::write slot");
        return false;
    }
    HP_DBG("stream=%p  vptr=%p  slot[%d]=%p", stream, orig_vptr, write_slot, orig_vptr[write_slot]);

    if (!g_patch.prepare(stream, HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long)))
        return false;
    g_orig_write = (write_fn_t)orig_vptr[write_slot];
    g_patch.patch_slot(write_slot, (void*)hooked_write);
    g_patch.commit(stream);

    HP_INFO("installed (slot %d → hooked_write, orig=%p)", write_slot, (void*)g_orig_write);
    return true;
}

static void flush_log() {
    if (!g_log.data || g_log.size == 0) {
        HP_INFO("log empty, nothing to write");
        return;
    }

    char path[1200];
    snprintf(path, sizeof(path), "%s/tty_hijack_%d.log.gz", g_logdir, (int)getpid());

    gzFile gz = gzopen(path, "wb9");
    if (!gz) {
        HP_ERR("gzopen(%s) failed: %s", path, strerror(errno));
        return;
    }
    int written = gzwrite(gz, g_log.data, (unsigned)g_log.size);
    gzclose(gz);
    if (written != (int)g_log.size)
        HP_ERR("gzwrite(%s) short write: %d of %zu bytes", path, written, g_log.size);
    HP_INFO("wrote %d bytes (%zu raw, %zu dropped on overflow) to %s", written, g_log.size,
            g_log.dropped, path);
}

static void uninstall() {
    // Runs from VMDeath and again from Agent_OnUnload — do the work once.
    if (g_cleaned.exchange(true)) return;

    // Hold the lock through flush+destroy: a JVM thread mid-write must either
    // append before the flush (its output lands in the file) or after destroy
    // (append drops).  Unlocking between revert and flush would silently
    // truncate the tail of the log.
    pthread_mutex_lock(&g_lock);
    if (g_patch.is_active()) {
        g_patch.shutdown(); // revert + disarm the static-dtor path
        g_orig_write = nullptr;
    }
    flush_log(); // no-op when the buffer was never allocated content
    g_log.destroy();
    pthread_mutex_unlock(&g_lock);

    HP_INFO("tty-hijack: patch reverted on VMDeath");
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI callbacks
// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    install();
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// ─────────────────────────────────────────────────────────────────────────────
// Agent entry
// ─────────────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    HP_INFO("loading (pid=%d)", (int)getpid());

    // Parse options: logdir=<path>,quiet
    if (options && options[0]) {
        char buf[2048];
        strncpy(buf, options, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        char* tok = strtok(buf, ",");
        while (tok) {
            if (strncmp(tok, "logdir=", 7) == 0) {
                strncpy(g_logdir, tok + 7, sizeof(g_logdir) - 1);
            } else if (strcmp(tok, "quiet") == 0) {
                g_quiet = true;
            }
            tok = strtok(nullptr, ",");
        }
    }
    HP_INFO("logdir='%s'  quiet=%s", g_logdir, g_quiet ? "yes" : "no");

    if (!g_log.init(LOG_BUFFER_BYTES)) {
        HP_ERR("log buffer alloc failed");
        return JNI_ERR;
    }

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("GetEnv failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
