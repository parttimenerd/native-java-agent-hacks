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

static constexpr int  VTABLE_SLOTS   = 32;   // defaultStream vtable is small
static constexpr int  WRITE_SLOT     = 1;    // vtable slot for write()
static constexpr int  LOG_INITIAL_KB = 256;  // initial buffer size

// ─────────────────────────────────────────────────────────────────────────────
// Thread-safe grow buffer
// ─────────────────────────────────────────────────────────────────────────────

struct LogBuffer {
    char*  data     = nullptr;
    size_t size     = 0;    // bytes used
    size_t capacity = 0;

    bool init(size_t initial) {
        data = (char*)malloc(initial);
        if (!data) return false;
        capacity = initial;
        size = 0;
        return true;
    }

    void append(const char* s, size_t n) {
        if (size + n > capacity) {
            size_t new_cap = capacity * 2 + n;
            char* p = (char*)realloc(data, new_cap);
            if (!p) return;    // drop rather than crash
            data = p;
            capacity = new_cap;
        }
        memcpy(data + size, s, n);
        size += n;
    }

    void destroy() { free(data); data = nullptr; size = capacity = 0; }
};

// ─────────────────────────────────────────────────────────────────────────────
// Global state
// ─────────────────────────────────────────────────────────────────────────────

typedef void (*write_fn_t)(void* self, const char* str, size_t len);

static write_fn_t             g_orig_write = nullptr;
static hp::InstanceVtablePatch g_patch;
static pthread_mutex_t        g_lock       = PTHREAD_MUTEX_INITIALIZER;
static LogBuffer              g_log;
static char                   g_logdir[1024] = ".";
static bool                   g_quiet        = false;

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
    void* tty_sym = hp::find_symbol("libjvm", "_tty");
    if (!tty_sym) {
        fprintf(stderr, "tty_hijack: _tty not found in libjvm\n");
        return false;
    }

    void* stream = *(void**)tty_sym;
    if (!stream) {
        fprintf(stderr, "tty_hijack: _tty is null (stream not yet initialised)\n");
        return false;
    }

    // Optionally verify the slot before patching
    void** orig_vptr = *(void***)stream;
    fprintf(stderr, "tty_hijack: stream=%p  vptr=%p  slot[1]=%p\n",
            stream, orig_vptr, orig_vptr[WRITE_SLOT]);

    if (!g_patch.prepare(stream, VTABLE_SLOTS)) return false;
    g_orig_write = (write_fn_t)orig_vptr[WRITE_SLOT];
    g_patch.patch_slot(WRITE_SLOT, (void*)hooked_write);
    g_patch.commit(stream);

    fprintf(stderr, "tty_hijack: installed (slot %d → hooked_write, orig=%p)\n",
            WRITE_SLOT, (void*)g_orig_write);
    return true;
}

static void flush_log() {
    if (!g_log.data || g_log.size == 0) {
        fprintf(stderr, "tty_hijack: log empty, nothing to write\n");
        return;
    }

    char path[1200];
    snprintf(path, sizeof(path), "%s/tty_hijack_%d.log.gz", g_logdir, (int)getpid());

    gzFile gz = gzopen(path, "wb9");   // level 9 compression
    if (!gz) {
        fprintf(stderr, "tty_hijack: gzopen(%s) failed: %s\n", path, strerror(errno));
        return;
    }
    int written = gzwrite(gz, g_log.data, (unsigned)g_log.size);
    gzclose(gz);

    fprintf(stderr, "tty_hijack: wrote %d bytes (%zu raw) to %s\n",
            written, g_log.size, path);
}

static void uninstall() {
    if (!g_patch.is_active()) return;

    pthread_mutex_lock(&g_lock);
    g_patch.revert();
    g_orig_write = nullptr;
    pthread_mutex_unlock(&g_lock);

    flush_log();
    g_log.destroy();
    fprintf(stderr, "tty_hijack: uninstalled\n");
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
    fprintf(stderr, "tty_hijack: loading (pid=%d)\n", (int)getpid());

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
    fprintf(stderr, "tty_hijack: logdir='%s'  quiet=%s\n",
            g_logdir, g_quiet ? "yes" : "no");

    if (!g_log.init(LOG_INITIAL_KB * 1024)) {
        fprintf(stderr, "tty_hijack: log buffer alloc failed\n");
        return JNI_ERR;
    }

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        fprintf(stderr, "tty_hijack: GetEnv failed\n");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
