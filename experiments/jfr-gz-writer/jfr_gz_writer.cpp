/*
 * jfr-gz-writer — intercepts JFR chunk write cycles and produces a
 * gzip-compressed recording at <chunk_path>.jfr.gz.
 *
 * Technique:
 *   Hook JfrSafepointWriteVMOperation::doit (vtable slot 0) via hp::VtablePatch.
 *
 *   On Write::doit():
 *     1. Navigate: this→service (+16)→storage (+32)→JfrChunkWriter (+32)
 *     2. Read the current fd at JfrChunkWriter+72.  If fd is valid (≥0), dup()
 *        it to keep a read reference, record the path, and spawn a compressor
 *        thread.
 *     3. Call original doit — JFR writes safepoint checkpoint events.
 *     4. The compressor thread polls CW[72] until it becomes -1
 *        (JfrChunkWriter::close() called by post_safepoint_write), then reads
 *        and gzip-compresses the completed chunk to <path>.gz.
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

#ifndef MAXPATHLEN
#  define MAXPATHLEN 1024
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
static char g_output_path[MAXPATHLEN] = {};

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

static bool fd_to_path(int fd, char* buf, size_t buflen) {
    if (fd < 0) return false;
#ifdef __APPLE__
    return fcntl(fd, F_GETPATH, buf) == 0 && buf[0];
#else
    char link[64];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, buf, buflen - 1);
    if (n > 0) { buf[n] = '\0'; return true; }
    return false;
#endif
    (void)buflen;
}

// ── Background compressor thread ─────────────────────────────────────────────

// Pre-allocated static task — only one compressor active at a time, so no
// heap allocation inside the doit hook (malloc at safepoint is forbidden).
struct CompressTask {
    int*  cw_fd_ptr;              // pointer into live CW struct
    int   dup_fd;                 // our read-only dup of the original fd
    char  jfr_path[MAXPATHLEN];   // path of the chunk file
    char  gz_path[MAXPATHLEN];    // output gz path
};
static CompressTask g_task;

// Tracks the dup-fd of the active compressor (-1 = none active).
static std::atomic<int>  g_active_dup_fd{-1};
static std::atomic<bool> g_drain_stop{false};
static pthread_t         g_compress_tid = 0;

static void* compress_thread(void* /*arg*/) {
    CompressTask* t = &g_task;

    // Poll CW[72] until JFR sets it to -1 or we're told to stop.
    // post_safepoint_write calls close_chunk → JfrChunkWriter::close,
    // which sets CW[72]=-1.  Typically < 50 ms.
    for (int i = 0; i < 2000; i++) {
        if (g_drain_stop.load(std::memory_order_acquire)) break;
        if (*t->cw_fd_ptr == -1) break;
        usleep(500);
    }

    if (g_drain_stop.load(std::memory_order_acquire)) {
        HP_INFO("jfr-gz-writer: compress_thread: stopped by VMDeath, skipping");
        close(t->dup_fd);
        g_active_dup_fd.store(-1, std::memory_order_release);
        return nullptr;
    }

    off_t extent = lseek(t->dup_fd, 0, SEEK_END);
    if (extent <= 0) {
        HP_ERR("jfr-gz-writer: compress_thread: chunk is empty (extent=%lld)", (long long)extent);
        close(t->dup_fd);
        g_active_dup_fd.store(-1, std::memory_order_release);
        return nullptr;
    }
    lseek(t->dup_fd, 0, SEEK_SET);

    gzFile gz = gzopen(t->gz_path, "wb");
    if (!gz) {
        HP_ERR("jfr-gz-writer: compress_thread: gzopen(%s) failed", t->gz_path);
        close(t->dup_fd);
        g_active_dup_fd.store(-1, std::memory_order_release);
        return nullptr;
    }

    char buf[65536];
    ssize_t n;
    while ((n = read(t->dup_fd, buf, sizeof(buf))) > 0) {
        if (gzwrite(gz, buf, (unsigned)n) == 0) {
            HP_ERR("jfr-gz-writer: gzwrite failed");
            break;
        }
    }

    gzclose(gz);
    close(t->dup_fd);

    HP_INFO("jfr-gz-writer: compressed %s → %s", t->jfr_path, t->gz_path);
    g_active_dup_fd.store(-1, std::memory_order_release);
    return nullptr;
}

// ── Hook function ─────────────────────────────────────────────────────────────

using doit_fn = void (*)(void* self);
static doit_fn g_orig_write_doit = nullptr;
static hp::VtablePatch g_patch_write;

static void hooked_write_doit(void* self) {
    // Always call original first — it writes safepoint checkpoint events.
    if (g_orig_write_doit) g_orig_write_doit(self);

    void* cw = get_chunk_writer(self);
    if (!cw) return;

    int* fd_ptr = (int*)((uint8_t*)cw + CW_OFFSET_FD);
    int  cur_fd = *fd_ptr;
    if (cur_fd < 0) return;

    // Skip if a compressor is already active for this chunk.
    if (g_active_dup_fd.load(std::memory_order_acquire) >= 0) return;

    // Determine chunk file path — F_GETPATH uses no malloc.
    char jfr_path[MAXPATHLEN] = {};
    if (!fd_to_path(cur_fd, jfr_path, sizeof(jfr_path))) {
        // Fallback: JfrChunk::path()
        if (g_chunk_path) {
            void* chunk = *(void**)((uint8_t*)cw + CW_OFFSET_CHUNK_PTR);
            if (chunk) {
                const char* p = g_chunk_path(chunk);
                if (p && *p) snprintf(jfr_path, sizeof(jfr_path), "%s", p);
            }
        }
    }
    if (!jfr_path[0]) {
        HP_ERR("jfr-gz-writer: could not determine chunk path — skipping");
        return;
    }

    // Build gz output path — stack buffers only, no malloc.
    char gz_path[MAXPATHLEN];
    if (g_output_path[0])
        snprintf(gz_path, sizeof(gz_path), "%s", g_output_path);
    else
        snprintf(gz_path, sizeof(gz_path), "%s.gz", jfr_path);

    int dup_fd = dup(cur_fd);
    if (dup_fd < 0) {
        HP_ERR("jfr-gz-writer: dup(%d) failed: %s", cur_fd, strerror(errno));
        return;
    }

    // Fill pre-allocated static task (no heap allocation at safepoint).
    g_task.cw_fd_ptr = fd_ptr;
    g_task.dup_fd    = dup_fd;
    snprintf(g_task.jfr_path, sizeof(g_task.jfr_path), "%s", jfr_path);
    snprintf(g_task.gz_path,  sizeof(g_task.gz_path),  "%s", gz_path);

    g_active_dup_fd.store(dup_fd, std::memory_order_release);
    HP_INFO("jfr-gz-writer: spawning compressor for %s", g_task.jfr_path);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
    if (pthread_create(&g_compress_tid, &attr, compress_thread, nullptr) != 0) {
        HP_ERR("jfr-gz-writer: pthread_create failed");
        pthread_attr_destroy(&attr);
        close(dup_fd);
        g_active_dup_fd.store(-1, std::memory_order_release);
        g_compress_tid = 0;
        return;
    }
    pthread_attr_destroy(&attr);
}

// ── install / uninstall ───────────────────────────────────────────────────────

static void install() {
    g_drain_stop.store(false, std::memory_order_relaxed);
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
    // Signal compress thread to stop and join before JFR tears down its structs.
    g_drain_stop.store(true, std::memory_order_release);
    pthread_t tid = g_compress_tid;
    if (tid != 0) {
        pthread_join(tid, nullptr);
        g_compress_tid = 0;
    }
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

    if (options) {
        const char* p = strstr(options, "output=");
        if (p) {
            p += 7;
            const char* end = strchr(p, ',');
            size_t len = end ? (size_t)(end - p) : strlen(p);
            if (len < sizeof(g_output_path))
                memcpy(g_output_path, p, len);
            HP_INFO("jfr-gz-writer: output path = %s", g_output_path);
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
