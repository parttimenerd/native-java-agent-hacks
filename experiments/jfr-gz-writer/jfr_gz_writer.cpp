/*
 * jfr-gz-writer — intercepts JFR chunk write cycles and produces a
 * gzip-compressed recording at <chunk_path>.jfr.gz.
 *
 * Technique:
 *   Hook JfrSafepointWriteVMOperation::doit (vtable slot 0) via hp::VtablePatch.
 *
 *   On Write::doit():
 *     1. Navigate: this→service (+16)→storage (+32)→JfrChunkWriter (+32)
 *     2. Read the current fd at JfrChunkWriter+72.  If fd is valid (-1 means
 *        chunk not yet open), dup() it to keep a read reference.
 *     3. Record the chunk file path via F_GETPATH / /proc/self/fd (fallback to
 *        JfrChunk::path() from JfrChunkWriter+80).
 *     4. Call original doit — JFR writes safepoint checkpoint events.
 *     5. Spawn a one-shot background thread that:
 *        a. Polls CW[72] until it becomes -1 (JfrChunkWriter::close() called).
 *        b. Reads the completed chunk file through the saved dup-fd.
 *        c. Compresses it to <path>.gz via GZIPOutputStream.
 *        d. Closes the dup-fd.
 *
 * JfrChunkWriter layout verified by disassembly of SapMachine 25 aarch64:
 *   +0:  char*    buf_base
 *   +8:  char*    buf_cur
 *   +72: int      fd          ← monitored for -1 (chunk closed)
 *   +80: JfrChunk*            ← path() returns const char*
 *
 * Object navigation verified by disassembly of JfrSafepointWriteVMOperation::doit:
 *   service      = *(void**)(this + 16)
 *   storage      = *(void**)(service + 32)
 *   chunk_writer = *(void**)(storage + 32)
 *
 * Why this approach:
 *   JfrChunkWriter uses a 1MB in-memory write buffer (MallocAdapter<1048576>).
 *   Actual os::write() calls happen in ConcurrentWriteOp::process (called by
 *   JfrStorage::write in pre_safepoint_write, which runs BEFORE doit) and in
 *   JfrChunkWriter::flush_chunk / close (called from post_safepoint_write, which
 *   runs AFTER doit).  Swapping the fd inside doit therefore misses most data.
 *   The dup+poll approach reads the finalized file after JFR has fully closed it.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🔬 Experimental internals
 */

#define HP_ALLOW_RAW_SLOT
#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"
#include "slots.h"
#include <zlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#ifdef __APPLE__
#  include <sys/param.h>
#endif

// ── Verified struct offsets (SapMachine 25 aarch64, disassembly-confirmed) ───

static constexpr int CW_OFFSET_FD           = 72;  // JfrChunkWriter: int fd
static constexpr int CW_OFFSET_CHUNK_PTR    = 80;  // JfrChunkWriter: JfrChunk*
static constexpr int SERVICE_OFFSET_STORAGE = 32;  // JfrRecorderService: JfrStorage*
static constexpr int STORAGE_OFFSET_CW      = 32;  // JfrStorage: JfrChunkWriter*
static constexpr int THIS_OFFSET_SERVICE    = 16;  // JfrSafepointWriteVMOperation: service ptr

// ── JfrChunk::path() function pointer ────────────────────────────────────────

using chunk_path_fn = const char* (*)(void* chunk);
static chunk_path_fn g_chunk_path = nullptr;

// Optional fixed output path (set via agent option output=<path>).
// When set, the agent writes the gz to this path instead of <chunk_path>.gz.
static std::string g_output_path;

// ── Navigate from doit 'this' → JfrChunkWriter* ──────────────────────────────

static void* get_chunk_writer(void* op_this) {
    void* service      = *(void**)((uint8_t*)op_this + THIS_OFFSET_SERVICE);
    if (!service) return nullptr;
    void* storage      = *(void**)((uint8_t*)service + SERVICE_OFFSET_STORAGE);
    if (!storage) return nullptr;
    void* chunk_writer = *(void**)((uint8_t*)storage + STORAGE_OFFSET_CW);
    return chunk_writer;
}

// ── Get path of an open fd ────────────────────────────────────────────────────

static std::string fd_to_path(int fd) {
    if (fd < 0) return {};
#ifdef __APPLE__
    char buf[MAXPATHLEN] = {};
    if (fcntl(fd, F_GETPATH, buf) == 0 && buf[0])
        return buf;
#else
    char link[64], buf[4096] = {};
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, buf, sizeof(buf) - 1);
    if (n > 0) { buf[n] = '\0'; return buf; }
#endif
    return {};
}

// ── Background compressor thread ─────────────────────────────────────────────
// Polls CW[72] until the chunk is closed (fd → -1), then compresses.

// Tracks the dup-fd of the active compressor (-1 = none active).
static std::atomic<int> g_active_dup_fd{-1};

struct CompressTask {
    int*        cw_fd_ptr;   // pointer into live CW struct
    int         dup_fd;      // our read-only dup of the original fd
    std::string jfr_path;    // path of the chunk file
    std::string gz_path;     // output gz path
};

static void* compress_thread(void* arg) {
    auto* t = static_cast<CompressTask*>(arg);

    // Poll CW[72] until JFR sets it to -1 (JfrChunkWriter::close called).
    // Post-safepoint_write calls close_chunk which calls JfrChunkWriter::close
    // which sets CW[72]=-1. This typically takes < 50ms.
    for (int i = 0; i < 2000; i++) {
        if (*t->cw_fd_ptr == -1) break;
        usleep(500);  // 0.5ms poll
    }
    HP_DBG("jfr-gz-writer: compress_thread: CW[fd]=%d after poll", *t->cw_fd_ptr);

    // Read the completed chunk file via our dup-fd.
    off_t extent = lseek(t->dup_fd, 0, SEEK_END);
    if (extent <= 0) {
        HP_ERR("jfr-gz-writer: compress_thread: chunk is empty (extent=%lld)", (long long)extent);
        close(t->dup_fd);
        g_active_dup_fd.store(-1);
        delete t;
        return nullptr;
    }
    lseek(t->dup_fd, 0, SEEK_SET);

    gzFile gz = gzopen(t->gz_path.c_str(), "wb");
    if (!gz) {
        HP_ERR("jfr-gz-writer: compress_thread: gzopen(%s) failed", t->gz_path.c_str());
        close(t->dup_fd);
        g_active_dup_fd.store(-1);
        delete t;
        return nullptr;
    }

    std::vector<char> buf(65536);
    ssize_t n;
    while ((n = read(t->dup_fd, buf.data(), buf.size())) > 0)
        gzwrite(gz, buf.data(), (unsigned)n);

    gzclose(gz);
    close(t->dup_fd);

    HP_INFO("jfr-gz-writer: compressed %s → %s", t->jfr_path.c_str(), t->gz_path.c_str());

    // Signal that this chunk's compressor is done — allow a new chunk to be picked up.
    g_active_dup_fd.store(-1);

    delete t;
    return nullptr;
}

// ── Hook function ─────────────────────────────────────────────────────────────

using doit_fn = void (*)(void* self);
static doit_fn g_orig_write_doit = nullptr;
static hp::VtablePatch g_patch_write;

static void hooked_write_doit(void* self) {
    HP_DBG("jfr-gz-writer: hooked_write_doit self=%p", self);

    void* cw = get_chunk_writer(self);
    HP_DBG("jfr-gz-writer: cw=%p", cw);

    // Always call original doit (writes checkpoint events at safepoint).
    if (g_orig_write_doit) g_orig_write_doit(self);

    if (!cw) return;

    int* fd_ptr = (int*)((uint8_t*)cw + CW_OFFSET_FD);
    int  cur_fd = *fd_ptr;
    if (cur_fd < 0) {
        HP_ERR("jfr-gz-writer: CW[fd]=%d — chunk not open, cannot compress", cur_fd);
        return;
    }

    // If a compressor is already active (for this or a previous chunk), skip.
    if (g_active_dup_fd.load() >= 0) return;

    // Determine file path.
    std::string jfr_path = fd_to_path(cur_fd);

    // Fallback: JfrChunk::path()
    if (jfr_path.empty() && g_chunk_path) {
        void* chunk = *(void**)((uint8_t*)cw + CW_OFFSET_CHUNK_PTR);
        if (chunk) {
            const char* p = g_chunk_path(chunk);
            if (p && *p) jfr_path = p;
        }
    }

    if (jfr_path.empty()) {
        HP_ERR("jfr-gz-writer: could not determine chunk path — skipping compression");
        return;
    }

    // Build gz output path: use fixed path if configured, else <jfr_path>.gz.
    std::string gz_path = g_output_path.empty() ? (jfr_path + ".gz") : g_output_path;

    // dup the fd so we can read the file even after JFR closes it.
    int dup_fd = dup(cur_fd);
    if (dup_fd < 0) {
        HP_ERR("jfr-gz-writer: dup(%d) failed: %s", cur_fd, strerror(errno));
        return;
    }

    // Register this chunk as active so subsequent doit calls don't spawn another compressor.
    g_active_dup_fd.store(dup_fd);

    auto* task = new CompressTask{fd_ptr, dup_fd, jfr_path, gz_path};
    HP_INFO("jfr-gz-writer: spawning compressor for %s", jfr_path.c_str());

    pthread_t tid;
    if (pthread_create(&tid, nullptr, compress_thread, task) != 0) {
        HP_ERR("jfr-gz-writer: pthread_create failed");
        close(dup_fd);
        g_active_dup_fd.store(-1);
        delete task;
        return;
    }
    pthread_detach(tid);
}

// ── install / uninstall ───────────────────────────────────────────────────────

static void install() {
    if (g_patch_write.apply("libjvm",
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.vtable_sym,
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.expected_slot,
                             (void*)hooked_write_doit)) {
        g_orig_write_doit = (doit_fn)g_patch_write.orig_fn;
        HP_INFO("jfr-gz-writer: JfrSafepointWriteVMOperation::doit hooked");
        HP_INFO("jfr-gz-writer: installed");
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointWriteVMOperation::doit");
    }
}

static void uninstall() {
    g_patch_write.revert();
    g_orig_write_doit = nullptr;
    HP_INFO("jfr-gz-writer: uninstalled");
}

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    install();
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// ── agent entry ───────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    // Parse optional "output=<path>" from agent options (comma-separated).
    if (options) {
        const char* p = strstr(options, "output=");
        if (p) {
            p += 7;  // skip "output="
            const char* end = strchr(p, ',');
            g_output_path = end ? std::string(p, end - p) : std::string(p);
            HP_INFO("jfr-gz-writer: output path = %s", g_output_path.c_str());
        }
    }

    g_chunk_path = (chunk_path_fn)hp::find_symbol("libjvm", "__ZNK8JfrChunk4pathEv");
    if (!g_chunk_path)
        HP_INFO("jfr-gz-writer: JfrChunk::path not found — will use F_GETPATH");

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("jfr-gz-writer: GetEnv failed");
        return JNI_ERR;
    }
    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    HP_INFO("jfr-gz-writer: loaded");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) { uninstall(); }
