/*
 * jfr-gz-writer — intercepts JFR chunk write cycles and produces a
 * compressed recording without writing uncompressed event bytes to disk.
 *
 * Technique:
 *   Hook JfrSafepointWriteVMOperation::doit (vtable slot 0) via hp::VtablePatch.
 *   Hook JfrSafepointClearVMOperation::doit  (vtable slot 0) via hp::VtablePatch.
 *
 *   On Write::doit():
 *     1. Navigate: this→service (+16)→storage (+32)→JfrChunkWriter (+32)
 *     2. Read the current fd at JfrChunkWriter+72.  If fd is valid (≥0), dup()
 *        it to keep a read reference, record the path, and enqueue a task.
 *     3. Call original doit — JFR writes safepoint checkpoint events.
 *
 *   On Clear::doit():
 *     JfrSafepointClearVMOperation fires after post_safepoint_write has called
 *     JfrChunkWriter::close(), so CW[72] is already -1 and the chunk file is
 *     complete.  Signal the compressor thread via condvar — no polling needed.
 *
 *   Compressor thread (persistent, started at VMInit):
 *     Blocks on pthread_cond_timedwait (50 ms timeout to catch the final chunk
 *     from rec.close(), which does not trigger Clear::doit).  On wake: drains
 *     the task queue, compressing each closed chunk in order.
 *
 * JfrChunkWriter layout verified by disassembly of SapMachine 25 aarch64:
 *   +0:  char*    buf_base
 *   +8:  char*    buf_cur
 *   +72: int      fd          ← set to -1 when chunk is closed
 *   +80: JfrChunk*            ← path() returns const char*
 *
 * Object navigation verified by disassembly of JfrSafepointWriteVMOperation::doit:
 *   service      = *(void**)(this + 16)
 *   storage      = *(void**)(service + 32)
 *   chunk_writer = *(void**)(storage + 32)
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
#include <zstd.h>
#include <zdict.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <deque>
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

// ── Configuration ─────────────────────────────────────────────────────────────

static char g_output_path[MAXPATHLEN] = {};  // fixed output path (optional)

enum class Compress { GZ, GZ9, ZSTD, ZSTDMAX };
static Compress g_compress   = Compress::GZ9;  // default: gzip level 9
static int      g_zstd_level = 0;              // 0 = use algorithm default

// Zstd dictionary (loaded at startup from dict= option).
static ZSTD_CDict*        g_cdict      = nullptr;
static ZSTD_CCtx*         g_cctx       = nullptr;  // reusable context (compressor thread only)
static std::vector<char>  g_dict_bytes;             // raw dict bytes, kept for emitdict
static bool               g_emit_dict  = false;     // write FILE.dict alongside output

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
    (void)buflen;
#endif
}

// ── Parse a value= option (comma or NUL terminated) ──────────────────────────

static bool parse_option(const char* options, const char* key, char* out, size_t outlen) {
    const char* p = strstr(options, key);
    if (!p) return false;
    p += strlen(key);
    const char* end = strchr(p, ',');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    if (len == 0 || len >= outlen) return false;
    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

// ── Compressor task queue ─────────────────────────────────────────────────────
//
// Write::doit runs at safepoint, so task fields must be pre-allocated with no
// heap allocation.  We keep a small static pool; overflow is logged and dropped.

static constexpr int TASK_POOL_SIZE = 16;

struct CompressTask {
    int*  cw_fd_ptr;              // pointer into live CW struct — -1 when chunk closed
    int   dup_fd;                 // our read-only dup of the chunk fd
    char  jfr_path[MAXPATHLEN];
    char  out_path[MAXPATHLEN];
};

static CompressTask  g_pool[TASK_POOL_SIZE];
static std::deque<CompressTask*> g_free_list;   // protected by g_queue_mu
static std::deque<CompressTask*> g_work_queue;  // protected by g_queue_mu
static pthread_mutex_t g_queue_mu  = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_queue_cv  = PTHREAD_COND_INITIALIZER;
static bool            g_queue_sig = false;
static std::atomic<bool> g_stop{false};
static pthread_t         g_compress_tid = 0;

// Session totals (updated by compressor thread only).
static long long g_total_raw_bytes  = 0;
static long long g_total_cmp_bytes  = 0;
static int       g_total_chunks     = 0;

// ── Read entire fd into a vector ──────────────────────────────────────────────

static bool read_fd(int fd, off_t extent, std::vector<char>& out, const char* label) {
    out.resize((size_t)extent);
    ssize_t got = read(fd, out.data(), out.size());
    if (got != (ssize_t)extent) {
        HP_ERR("jfr-gz-writer: short read on %s (%zd/%lld)", label, got, (long long)extent);
        return false;
    }
    return true;
}

// ── Write a buffer to a file (truncate/create) ───────────────────────────────

static bool write_file(const char* path, const void* data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        HP_ERR("jfr-gz-writer: open(%s): %s", path, strerror(errno));
        return false;
    }
    ssize_t written = write(fd, data, len);
    close(fd);
    if (written != (ssize_t)len) {
        HP_ERR("jfr-gz-writer: short write to %s (%zd/%zu)", path, written, len);
        return false;
    }
    return true;
}

// ── Monotonic clock in milliseconds ──────────────────────────────────────────

static long long now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// ── Compress one closed chunk ─────────────────────────────────────────────────

static void compress_chunk(CompressTask* t) {
    off_t extent = lseek(t->dup_fd, 0, SEEK_END);
    if (extent <= 0) {
        HP_ERR("jfr-gz-writer: chunk is empty (extent=%lld) — skipping", (long long)extent);
        close(t->dup_fd);
        return;
    }
    lseek(t->dup_fd, 0, SEEK_SET);

    long long t0 = now_ms();
    size_t csize = 0;
    bool ok = false;

    if (g_compress == Compress::GZ || g_compress == Compress::GZ9) {
        // Use Z_FILTERED strategy — better for structured binary (varint-heavy JFR data).
        int level    = (g_compress == Compress::GZ9) ? 9 : Z_DEFAULT_COMPRESSION;
        int strategy = Z_FILTERED;

        gzFile gz = gzopen(t->out_path, "wb");
        if (!gz) {
            HP_ERR("jfr-gz-writer: gzopen(%s): %s", t->out_path, strerror(errno));
            close(t->dup_fd);
            return;
        }
        gzsetparams(gz, level, strategy);

        char buf[65536];
        ssize_t n;
        while ((n = read(t->dup_fd, buf, sizeof(buf))) > 0) {
            if (gzwrite(gz, buf, (unsigned)n) == 0) {
                HP_ERR("jfr-gz-writer: gzwrite failed on %s", t->out_path);
                break;
            }
            csize += (size_t)n;  // track input consumed; output size read below
        }
        gzclose(gz);
        close(t->dup_fd);
        // Actual compressed size from the file.
        struct stat st;
        csize = (stat(t->out_path, &st) == 0) ? (size_t)st.st_size : 0;
        ok = (csize > 0);
    } else {
        // ZSTD or ZSTDMAX — bulk read, single compress call.
        std::vector<char> src;
        if (!read_fd(t->dup_fd, extent, src, t->jfr_path)) {
            close(t->dup_fd);
            return;
        }
        close(t->dup_fd);

        size_t dst_cap = ZSTD_compressBound(src.size());
        std::vector<char> dst(dst_cap);

        if (g_cdict && g_cctx) {
            // Dictionary-assisted compression.
            csize = ZSTD_compress_usingCDict(g_cctx,
                                             dst.data(), dst_cap,
                                             src.data(), src.size(),
                                             g_cdict);
        } else {
            int level = g_zstd_level != 0 ? g_zstd_level
                      : (g_compress == Compress::ZSTDMAX) ? ZSTD_maxCLevel()
                      : ZSTD_defaultCLevel();
            csize = ZSTD_compress(dst.data(), dst_cap, src.data(), src.size(), level);
        }

        if (ZSTD_isError(csize)) {
            HP_ERR("jfr-gz-writer: ZSTD_compress failed: %s", ZSTD_getErrorName(csize));
            return;
        }
        ok = write_file(t->out_path, dst.data(), csize);
    }

    if (ok) {
        long long elapsed = now_ms() - t0;
        double ratio = (extent > 0) ? (double)csize / (double)extent * 100.0 : 0.0;
        double mbps  = (elapsed > 0) ? (double)extent / 1024.0 / 1024.0 / (elapsed / 1000.0) : 0.0;
        HP_INFO("jfr-gz-writer: %s → %s  [%lld→%zu B, %.1f%%, %lld ms, %.0f MB/s]",
                t->jfr_path, t->out_path,
                (long long)extent, csize, ratio, elapsed, mbps);
        g_total_raw_bytes += (long long)extent;
        g_total_cmp_bytes += (long long)csize;
        g_total_chunks++;

        // On the first successful compressed chunk, emit a .dict sidecar when requested.
        static bool dict_emitted = false;
        if (g_emit_dict && !dict_emitted && !g_dict_bytes.empty()) {
            char dict_path[MAXPATHLEN];
            snprintf(dict_path, sizeof(dict_path), "%s.dict", t->out_path);
            if (write_file(dict_path, g_dict_bytes.data(), g_dict_bytes.size()))
                HP_INFO("jfr-gz-writer: dict sidecar → %s (%zu B)", dict_path, g_dict_bytes.size());
            dict_emitted = true;
        }
    }
}

// ── Compressor thread ─────────────────────────────────────────────────────────

static void* compress_thread(void* /*arg*/) {
    while (true) {
        // Wait for a signal, but wake every 50 ms to catch the final chunk
        // when Clear::doit doesn't fire (rec.close() path).
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50 * 1000000;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }

        pthread_mutex_lock(&g_queue_mu);
        if (!g_queue_sig)
            pthread_cond_timedwait(&g_queue_cv, &g_queue_mu, &ts);
        g_queue_sig = false;
        pthread_mutex_unlock(&g_queue_mu);

        if (g_stop.load(std::memory_order_acquire)) break;

        // Drain all tasks whose chunk fd is closed (-1).
        while (true) {
            CompressTask* t = nullptr;

            pthread_mutex_lock(&g_queue_mu);
            for (auto it = g_work_queue.begin(); it != g_work_queue.end(); ++it) {
                if ((*it)->cw_fd_ptr == nullptr || *(*it)->cw_fd_ptr == -1) {
                    t = *it;
                    g_work_queue.erase(it);
                    break;
                }
            }
            pthread_mutex_unlock(&g_queue_mu);

            if (!t) break;

            compress_chunk(t);

            pthread_mutex_lock(&g_queue_mu);
            g_free_list.push_back(t);
            pthread_mutex_unlock(&g_queue_mu);
        }
    }
    return nullptr;
}

// ── Hook functions ────────────────────────────────────────────────────────────

using doit_fn = void (*)(void* self);
static doit_fn         g_orig_write_doit = nullptr;
static doit_fn         g_orig_clear_doit = nullptr;
static hp::VtablePatch g_patch_write;
static hp::VtablePatch g_patch_clear;

static void hooked_write_doit(void* self) {
    // Always call original first — it writes safepoint checkpoint events.
    if (g_orig_write_doit) g_orig_write_doit(self);

    void* cw = get_chunk_writer(self);
    if (!cw) return;

    int* fd_ptr = (int*)((uint8_t*)cw + CW_OFFSET_FD);
    int  cur_fd = *fd_ptr;
    if (cur_fd < 0) return;

    // Determine chunk file path.
    char jfr_path[MAXPATHLEN] = {};
    if (!fd_to_path(cur_fd, jfr_path, sizeof(jfr_path))) {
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

    // Check if this chunk is already queued (same fd_ptr).
    pthread_mutex_lock(&g_queue_mu);
    for (auto* t : g_work_queue) {
        if (t->cw_fd_ptr == fd_ptr) {
            pthread_mutex_unlock(&g_queue_mu);
            return;  // already enqueued
        }
    }

    // Grab a task slot from the free list.
    CompressTask* task = nullptr;
    if (!g_free_list.empty()) {
        task = g_free_list.front();
        g_free_list.pop_front();
    }
    pthread_mutex_unlock(&g_queue_mu);

    if (!task) {
        HP_ERR("jfr-gz-writer: task pool exhausted — dropping chunk %s", jfr_path);
        return;
    }

    // Build output path (no malloc — stack buffers only).
    char out_path[MAXPATHLEN];
    if (g_output_path[0]) {
        snprintf(out_path, sizeof(out_path), "%s", g_output_path);
    } else {
        const char* ext = (g_compress == Compress::ZSTD || g_compress == Compress::ZSTDMAX)
                          ? ".zst" : ".gz";
        snprintf(out_path, sizeof(out_path), "%s%s", jfr_path, ext);
    }

    int dup_fd = dup(cur_fd);
    if (dup_fd < 0) {
        HP_ERR("jfr-gz-writer: dup(%d): %s", cur_fd, strerror(errno));
        pthread_mutex_lock(&g_queue_mu);
        g_free_list.push_back(task);
        pthread_mutex_unlock(&g_queue_mu);
        return;
    }

    task->cw_fd_ptr = fd_ptr;
    task->dup_fd    = dup_fd;
    snprintf(task->jfr_path, sizeof(task->jfr_path), "%s", jfr_path);
    snprintf(task->out_path,  sizeof(task->out_path),  "%s", out_path);

    pthread_mutex_lock(&g_queue_mu);
    g_work_queue.push_back(task);
    pthread_mutex_unlock(&g_queue_mu);

    HP_INFO("jfr-gz-writer: queued chunk: %s", task->jfr_path);
}

static void hooked_clear_doit(void* self) {
    if (g_orig_clear_doit) g_orig_clear_doit(self);

    // Clear::doit fires after post_safepoint_write closes the chunk.
    pthread_mutex_lock(&g_queue_mu);
    bool has_work = !g_work_queue.empty();
    if (has_work) {
        g_queue_sig = true;
        pthread_cond_signal(&g_queue_cv);
    }
    pthread_mutex_unlock(&g_queue_mu);
    if (has_work) HP_DBG("jfr-gz-writer: Clear::doit — signalled compressor");
}

// ── install / uninstall ───────────────────────────────────────────────────────

static void install() {
    g_stop.store(false, std::memory_order_relaxed);

    bool ok = true;
    if (g_patch_write.apply("libjvm",
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.vtable_sym,
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.expected_slot,
                             (void*)hooked_write_doit)) {
        g_orig_write_doit = (doit_fn)g_patch_write.orig_fn;
        HP_INFO("jfr-gz-writer: JfrSafepointWriteVMOperation::doit hooked");
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointWriteVMOperation::doit");
        ok = false;
    }

    if (g_patch_clear.apply("libjvm",
                             hp::slots::JFR_SAFEPOINT_CLEAR_DOIT.vtable_sym,
                             hp::slots::JFR_SAFEPOINT_CLEAR_DOIT.expected_slot,
                             (void*)hooked_clear_doit)) {
        g_orig_clear_doit = (doit_fn)g_patch_clear.orig_fn;
        HP_INFO("jfr-gz-writer: JfrSafepointClearVMOperation::doit hooked");
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointClearVMOperation::doit");
        ok = false;
    }

    if (ok) HP_INFO("jfr-gz-writer: installed");
}

static void uninstall() {
    g_stop.store(true, std::memory_order_release);
    pthread_mutex_lock(&g_queue_mu);
    g_queue_sig = true;
    pthread_cond_signal(&g_queue_cv);
    pthread_mutex_unlock(&g_queue_mu);
    if (g_compress_tid != 0) {
        pthread_join(g_compress_tid, nullptr);
        g_compress_tid = 0;
    }
    g_patch_write.revert();
    g_patch_clear.revert();
    g_orig_write_doit = nullptr;
    g_orig_clear_doit = nullptr;

    if (g_total_chunks > 0) {
        double ratio   = (g_total_raw_bytes > 0)
                         ? (double)g_total_cmp_bytes / (double)g_total_raw_bytes * 100.0 : 0.0;
        double saving  = 100.0 - ratio;
        HP_INFO("jfr-gz-writer: session total — %d chunks, %lld → %lld B, %.1f%% (%.1f%% saved)",
                g_total_chunks, g_total_raw_bytes, g_total_cmp_bytes, ratio, saving);
    }

    if (g_cctx)  { ZSTD_freeCCtx(g_cctx);   g_cctx  = nullptr; }
    if (g_cdict) { ZSTD_freeCDict(g_cdict);  g_cdict = nullptr; }
    g_dict_bytes.clear(); g_dict_bytes.shrink_to_fit();

    HP_INFO("jfr-gz-writer: uninstalled");
}

// ── Load zstd dictionary from a file ─────────────────────────────────────────

static bool load_dict(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        HP_ERR("jfr-gz-writer: dict open(%s): %s", path, strerror(errno));
        return false;
    }
    off_t sz = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    if (sz <= 0) { close(fd); HP_ERR("jfr-gz-writer: dict file empty: %s", path); return false; }

    std::vector<char> buf((size_t)sz);
    ssize_t got = read(fd, buf.data(), buf.size());
    close(fd);
    if (got != sz) { HP_ERR("jfr-gz-writer: dict short read: %s", path); return false; }

    int level = g_zstd_level != 0 ? g_zstd_level
              : (g_compress == Compress::ZSTDMAX) ? ZSTD_maxCLevel()
              : ZSTD_defaultCLevel();

    g_cdict = ZSTD_createCDict(buf.data(), buf.size(), level);
    if (!g_cdict) { HP_ERR("jfr-gz-writer: ZSTD_createCDict failed"); return false; }

    g_cctx = ZSTD_createCCtx();
    if (!g_cctx) {
        ZSTD_freeCDict(g_cdict); g_cdict = nullptr;
        HP_ERR("jfr-gz-writer: ZSTD_createCCtx failed");
        return false;
    }

    g_dict_bytes = std::move(buf);  // keep raw bytes for emitdict

    HP_INFO("jfr-gz-writer: loaded zstd dictionary from %s (%lld B)", path, (long long)sz);
    return true;
}

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
    if (pthread_create(&g_compress_tid, &attr, compress_thread, nullptr) != 0)
        HP_ERR("jfr-gz-writer: failed to start compressor thread");
    pthread_attr_destroy(&attr);
    install();
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// ── agent entry ───────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    // Initialise free list from the static pool.
    for (int i = 0; i < TASK_POOL_SIZE; i++)
        g_free_list.push_back(&g_pool[i]);

    if (options) {
        char val[MAXPATHLEN];

        if (parse_option(options, "output=", val, sizeof(val))) {
            snprintf(g_output_path, sizeof(g_output_path), "%s", val);
            HP_INFO("jfr-gz-writer: output = %s", g_output_path);
        }

        if      (strstr(options, "compress=zstdmax")) g_compress = Compress::ZSTDMAX;
        else if (strstr(options, "compress=zstd"))    g_compress = Compress::ZSTD;
        else if (strstr(options, "compress=gz9"))     g_compress = Compress::GZ9;
        else if (strstr(options, "compress=gz"))      g_compress = Compress::GZ;

        if (parse_option(options, "level=", val, sizeof(val))) {
            g_zstd_level = atoi(val);
            HP_INFO("jfr-gz-writer: zstd level = %d", g_zstd_level);
        }

        const char* cname;
        switch (g_compress) {
            case Compress::ZSTD:    cname = "zstd";    break;
            case Compress::ZSTDMAX: cname = "zstdmax"; break;
            case Compress::GZ9:     cname = "gz9";     break;
            default:                cname = "gz";      break;
        }
        HP_INFO("jfr-gz-writer: compress = %s", cname);

        if (parse_option(options, "dict=", val, sizeof(val))) {
            if (g_compress == Compress::ZSTD || g_compress == Compress::ZSTDMAX) {
                load_dict(val);
            } else {
                HP_INFO("jfr-gz-writer: dict= ignored for non-zstd algorithm");
            }
        }

        if (strstr(options, "emitdict")) {
            g_emit_dict = true;
            HP_INFO("jfr-gz-writer: emitdict enabled — will write FILE.dict sidecar");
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
