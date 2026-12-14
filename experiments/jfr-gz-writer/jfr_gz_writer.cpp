/*
 * jfr-gz-writer — intercepts JFR chunk write cycles and produces a
 * compressed recording without writing uncompressed event bytes to disk.
 *
 * Data flow:
 *   JfrChunkWriter::close            (hp::InlinePatch; primary "chunk done" hook)
 *   JfrSafepointWriteVMOperation::doit (vtable patch; periodic rotation)
 *     → enqueue_open_chunk(cw): dup() the chunk fd, record its path, push a
 *       pre-allocated CompressTask (no malloc at the safepoint)
 *   JfrSafepointClearVMOperation::doit (vtable patch) → signal the compressor
 *   compressor thread (started at VMInit): waits on a condvar (50 ms timeout),
 *     compresses every task whose chunk fd field is -1 (chunk closed) with
 *     zlib or zstd into output=<path> (or <chunk>.gz/.zst)
 *   VMDeath / Agent_OnUnload → uninstall(): drain the queue, revert patches,
 *     fall back to compressing the chunk file found on disk if no hook fired,
 *     delete the raw filename= output.
 *
 *   Requires disk-mode recording (-XX:StartFlightRecording=disk=true,...);
 *   memory-mode recordings never write chunk files.
 *
 * JfrChunkWriter is not in gHotSpotVMStructs, so the offset of its int fd
 * field is not hard-coded (AGENTS.md rule 5): find_fd_field() scans the
 * object's int fields for the one holding an open fd whose path ends in
 * ".jfr" — the chunk file — and caches that offset.  The JfrChunkWriter* comes
 * from the zero-arg accessor JfrRepository::chunkwriter() (or `this` in the
 * close hook), so no other JFR object layout is touched.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux.
 * Category: 🔬 Experimental internals
 */

#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "slots.h"
#include <zlib.h>
#include <zstd.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>
#include <dirent.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <string>
#include <vector>
#ifdef __APPLE__
#include <sys/param.h>
#endif

#ifndef MAXPATHLEN
#define MAXPATHLEN 1024
#endif

using chunkwriter_fn = void* (*)(); // JfrRepository::chunkwriter()
static chunkwriter_fn g_chunkwriter_fn = nullptr;

// ── Configuration ─────────────────────────────────────────────────────────────

static char g_output_path[MAXPATHLEN] = {}; // fixed output path (optional)

enum class Compress { GZ, GZ9, ZSTD, ZSTDMAX };
static Compress g_compress = Compress::GZ9; // default: gzip level 9
static int g_zstd_level = 0;                // 0 = use algorithm default

// ── Get path of an open fd ────────────────────────────────────────────────────

static bool fd_to_path(int fd, char* buf, size_t buflen) {
    if (fd < 0) return false;
#ifdef __APPLE__
    return fcntl(fd, F_GETPATH, buf) == 0 && buf[0];
#else
    char link[64];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, buf, buflen - 1);
    if (n > 0) {
        buf[n] = '\0';
        return true;
    }
    return false;
#endif
}

static bool ends_with(const char* s, const char* suffix) {
    size_t n = strlen(s), k = strlen(suffix);
    return n >= k && strcmp(s + n - k, suffix) == 0;
}

// ── JfrChunkWriter fd field discovery ────────────────────────────────────────
// The chunk writer's fd is the int field that holds an open descriptor of a
// *.jfr file.  Discovered on the first call that sees an open chunk, then
// cached; -1 in that field means "chunk closed".

static constexpr int kFdScanEnd = 256; // bytes of JfrChunkWriter scanned
static std::atomic<int> g_fd_off{-1};

static int* find_fd_field(void* cw, char* path, size_t pathlen) {
    int off = g_fd_off.load(std::memory_order_acquire);
    if (off >= 0) {
        int* p = (int*)((uint8_t*)cw + off);
        if (*p < 0 || (fd_to_path(*p, path, pathlen) && ends_with(path, ".jfr"))) return p;
        return nullptr; // cached field no longer looks like the chunk fd
    }
    for (off = 8; off + (int)sizeof(int) <= kFdScanEnd; off += sizeof(int)) {
        int v = *(int*)((uint8_t*)cw + off);
        if (v < 3 || fcntl(v, F_GETFD) < 0) continue;
        if (fd_to_path(v, path, pathlen) && ends_with(path, ".jfr")) {
            g_fd_off.store(off, std::memory_order_release);
            HP_INFO("jfr-gz-writer: JfrChunkWriter fd field discovered at +%d", off);
            return (int*)((uint8_t*)cw + off);
        }
    }
    return nullptr;
}

// ── Parse a value= option (comma or NUL terminated) ──────────────────────────

static bool parse_option(const char* options, const char* key, char* out, size_t outlen) {
    // Match the key only at a token boundary (start of string or just after a
    // comma). A bare strstr would also match a key embedded in another option's
    // value (e.g. the path "output=/tmp/level=3/x" would make "level=" misfire).
    const size_t klen = strlen(key);
    for (const char* p = options; *p; ++p) {
        const bool at_boundary = (p == options) || (p[-1] == ',');
        if (at_boundary && strncmp(p, key, klen) == 0) {
            const char* v = p + klen;
            const char* end = strchr(v, ',');
            size_t len = end ? (size_t)(end - v) : strlen(v);
            if (len == 0 || len >= outlen) return false;
            memcpy(out, v, len);
            out[len] = '\0';
            return true;
        }
    }
    return false;
}

// True when a comma-separated option string contains an exact `key=value` token
// (key matched at a token boundary, value extending to the next comma or NUL).
// Used for enum-style options so a value embedded in another option (e.g. a
// path) cannot misfire the way a bare strstr would.
static bool has_token(const char* options, const char* key, const char* value) {
    const size_t klen = strlen(key);
    const size_t vlen = strlen(value);
    for (const char* p = options; *p; ++p) {
        const bool at_boundary = (p == options) || (p[-1] == ',');
        if (at_boundary && strncmp(p, key, klen) == 0 && strncmp(p + klen, value, vlen) == 0 &&
            (p[klen + vlen] == ',' || p[klen + vlen] == '\0')) {
            return true;
        }
    }
    return false;
}

// ── Compressor task queue ─────────────────────────────────────────────────────
//
// Write::doit runs at safepoint, so task fields must be pre-allocated with no
// heap allocation.  We keep a small static pool; overflow is logged and dropped.

static constexpr int TASK_POOL_SIZE = 16;

struct CompressTask {
    int* cw_fd_ptr; // pointer into live CW struct — -1 when chunk closed
    int dup_fd;     // our read-only dup of the chunk fd
    char jfr_path[MAXPATHLEN];
    char out_path[MAXPATHLEN];
};

static CompressTask g_pool[TASK_POOL_SIZE];
static std::deque<CompressTask*> g_free_list;  // protected by g_queue_mu
static std::deque<CompressTask*> g_work_queue; // protected by g_queue_mu
static pthread_mutex_t g_queue_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_queue_cv = PTHREAD_COND_INITIALIZER;
static bool g_queue_sig = false;
static std::atomic<bool> g_stop{false};
static pthread_t g_compress_tid = 0;

// Session totals (updated by compressor thread only).
static long long g_total_raw_bytes = 0;
static long long g_total_cmp_bytes = 0;
static int g_total_chunks = 0;

// ── Read entire fd into a vector ──────────────────────────────────────────────

static bool read_fd(int fd, off_t extent, std::vector<char>& out, const char* label) {
    out.resize((size_t)extent);
    // read(2) may return short (signal, pipe/socket limit) — loop with EINTR
    // retry; a single call against a GB-scale chunk would spuriously fail.
    size_t off = 0;
    while (off < out.size()) {
        ssize_t got = read(fd, out.data() + off, out.size() - off);
        if (got < 0) {
            if (errno == EINTR) continue;
            HP_ERR("jfr-gz-writer: read error on %s: %s", label, strerror(errno));
            return false;
        }
        if (got == 0) break; // EOF
        off += (size_t)got;
    }
    if (off != out.size()) {
        HP_ERR("jfr-gz-writer: short read on %s (%zu/%lld)", label, off, (long long)extent);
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
    // write(2) may return short — loop with EINTR retry.
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, (const char*)data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            HP_ERR("jfr-gz-writer: write error to %s: %s", path, strerror(errno));
            ok = false;
            break;
        }
        off += (size_t)w;
    }
    close(fd);
    if (!ok) return false;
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
        int level = (g_compress == Compress::GZ9) ? 9 : Z_DEFAULT_COMPRESSION;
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
            csize += (size_t)n; // track input consumed; output size read below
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

        int level = g_zstd_level != 0                   ? g_zstd_level
                    : (g_compress == Compress::ZSTDMAX) ? ZSTD_maxCLevel()
                                                        : ZSTD_defaultCLevel();
        csize = ZSTD_compress(dst.data(), dst_cap, src.data(), src.size(), level);

        if (ZSTD_isError(csize)) {
            HP_ERR("jfr-gz-writer: ZSTD_compress failed: %s", ZSTD_getErrorName(csize));
            return;
        }
        ok = write_file(t->out_path, dst.data(), csize);
    }

    if (ok) {
        long long elapsed = now_ms() - t0;
        double ratio = (extent > 0) ? (double)csize / (double)extent * 100.0 : 0.0;
        double mbps = (elapsed > 0) ? (double)extent / 1024.0 / 1024.0 / (elapsed / 1000.0) : 0.0;
        HP_INFO("jfr-gz-writer: %s → %s  [%lld→%zu B, %.1f%%, %lld ms, %.0f MB/s]", t->jfr_path,
                t->out_path, (long long)extent, csize, ratio, elapsed, mbps);
        g_total_raw_bytes += (long long)extent;
        g_total_cmp_bytes += (long long)csize;
        g_total_chunks++;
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
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }

        pthread_mutex_lock(&g_queue_mu);
        if (!g_queue_sig) pthread_cond_timedwait(&g_queue_cv, &g_queue_mu, &ts);
        g_queue_sig = false;
        pthread_mutex_unlock(&g_queue_mu);

        if (g_stop.load(std::memory_order_acquire)) {
            // Drain any remaining tasks before exiting.
            // At this point cw_fd_ptr may be dangling (JVM teardown), so
            // treat all queued tasks as ready regardless of fd state.
            while (true) {
                CompressTask* t = nullptr;
                pthread_mutex_lock(&g_queue_mu);
                if (!g_work_queue.empty()) {
                    t = g_work_queue.front();
                    g_work_queue.pop_front();
                }
                pthread_mutex_unlock(&g_queue_mu);
                if (!t) break;
                t->cw_fd_ptr = nullptr; // mark as not tracking fd
                compress_chunk(t);
                pthread_mutex_lock(&g_queue_mu);
                g_free_list.push_back(t);
                pthread_mutex_unlock(&g_queue_mu);
            }
            break;
        }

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
//
// 1. JfrChunkWriter::close()  [InlinePatch, non-virtual] — every chunk close:
//    periodic rotation AND the final rec.close() flush.  At entry the fd is
//    still open (dup + path), after the original it is -1 (chunk complete).
// 2. JfrSafepointWriteVMOperation::doit()  [vtable] — periodic rotation only;
//    a second enqueue path in case the inline patch could not be installed.
// 3. JfrSafepointClearVMOperation::doit()  [vtable] — runs after the chunk
//    was closed; wakes the compressor.

using doit_fn = void (*)(void* self);
using close_fn = void (*)(void* self);

static doit_fn g_orig_write_doit = nullptr;
static doit_fn g_orig_clear_doit = nullptr;
static close_fn g_orig_cw_close = nullptr;

static hp::VtablePatch<doit_fn> g_patch_write;
static hp::VtablePatch<doit_fn> g_patch_clear;
static hp::InlinePatch<close_fn> g_patch_cw_close;

// Enqueue a chunk for compression.  fd must be open when called.
// Returns true on success; false if pool exhausted or dup failed.
static bool enqueue_chunk(int* fd_ptr, int cur_fd, const char* jfr_path, const char* out_path) {
    pthread_mutex_lock(&g_queue_mu);
    for (auto* t : g_work_queue) {
        // Dedup on chunk identity (its path), NOT cw_fd_ptr: after rotation a
        // JfrChunkWriter object is reused with the same fd field slot, so the
        // pointer key would silently drop chunk N+1 — chunk paths are unique.
        if (strncmp(t->jfr_path, jfr_path, sizeof(t->jfr_path)) == 0) {
            pthread_mutex_unlock(&g_queue_mu);
            return true; // this chunk already queued
        }
    }
    CompressTask* task = nullptr;
    if (!g_free_list.empty()) {
        task = g_free_list.front();
        g_free_list.pop_front();
    }
    pthread_mutex_unlock(&g_queue_mu);

    if (!task) {
        HP_ERR("jfr-gz-writer: task pool exhausted — dropping chunk %s", jfr_path);
        return false;
    }

    int dup_fd = dup(cur_fd);
    if (dup_fd < 0) {
        HP_ERR("jfr-gz-writer: dup(%d): %s", cur_fd, strerror(errno));
        pthread_mutex_lock(&g_queue_mu);
        g_free_list.push_back(task);
        pthread_mutex_unlock(&g_queue_mu);
        return false;
    }

    task->cw_fd_ptr = fd_ptr;
    task->dup_fd = dup_fd;
    snprintf(task->jfr_path, sizeof(task->jfr_path), "%s", jfr_path);
    snprintf(task->out_path, sizeof(task->out_path), "%s", out_path);

    pthread_mutex_lock(&g_queue_mu);
    g_work_queue.push_back(task);
    pthread_mutex_unlock(&g_queue_mu);

    HP_INFO("jfr-gz-writer: queued chunk: %s", jfr_path);
    return true;
}

// Signal compressor that at least one task is ready.
static void signal_compressor() {
    pthread_mutex_lock(&g_queue_mu);
    if (!g_work_queue.empty()) {
        g_queue_sig = true;
        pthread_cond_signal(&g_queue_cv);
    }
    pthread_mutex_unlock(&g_queue_mu);
}

// Build output path from jfr_path (appends .gz / .zst or uses g_output_path).
static void make_out_path(const char* jfr_path, char* out_path, size_t outlen) {
    // When output= is fixed and chunk rotation produces several chunks, each
    // would otherwise write to the SAME path — chunk N+1 truncating chunk N.
    // First chunk keeps the requested name verbatim (single-chunk flows and
    // validate.py depend on it); later chunks get a .partNNN suffix.
    static std::atomic<unsigned> s_output_seq{0};
    const char* ext =
        (g_compress == Compress::ZSTD || g_compress == Compress::ZSTDMAX) ? ".zst" : ".gz";
    if (g_output_path[0]) {
        unsigned seq = s_output_seq.fetch_add(1, std::memory_order_relaxed);
        if (seq == 0) {
            snprintf(out_path, outlen, "%s", g_output_path);
        } else {
            snprintf(out_path, outlen, "%s.part%03u%s", g_output_path, seq, ext);
        }
        return;
    }
    snprintf(out_path, outlen, "%s%s", jfr_path, ext);
}

// If `cw` (a JfrChunkWriter*) has an open chunk, queue it for compression.
static void enqueue_open_chunk(void* cw) {
    char jfr_path[MAXPATHLEN] = {};
    int* fd_ptr = find_fd_field(cw, jfr_path, sizeof(jfr_path));
    if (!fd_ptr || *fd_ptr < 0) return;
    char out_path[MAXPATHLEN];
    make_out_path(jfr_path, out_path, sizeof(out_path));
    enqueue_chunk(fd_ptr, *fd_ptr, jfr_path, out_path);
}

// JfrChunkWriter::close(): self = JfrChunkWriter*, fd still open at entry.
static void hooked_cw_close(void* self) {
    enqueue_open_chunk(self);
    if (g_orig_cw_close) g_orig_cw_close(self); // closes the fd, sets it to -1
    signal_compressor();
}

// safepoint_write() closes the chunk before returning, so enqueue first.
static void hooked_write_doit(void* self) {
    if (void* cw = g_chunkwriter_fn ? g_chunkwriter_fn() : nullptr) enqueue_open_chunk(cw);
    if (g_orig_write_doit) g_orig_write_doit(self);
    signal_compressor();
}

static void hooked_clear_doit(void* self) {
    if (g_orig_clear_doit) g_orig_clear_doit(self);
    signal_compressor();
}

// ── Shutdown fallback ─────────────────────────────────────────────────────────
//
// If no hook queued a chunk (e.g. the inline patch failed and no periodic
// rotation happened), find the chunk file on disk at shutdown:
//  1. the JFR repository "<tmpdir>/<timestamp>_<PID>/*.jfr" (largest file),
//  2. the filename= output: output=X.gz → X.

// Compress one file synchronously; true if it produced output.
static bool compress_file(const char* jfr_path, const char* out_path) {
    struct stat st;
    if (stat(jfr_path, &st) != 0 || st.st_size < 4) return false;
    HP_INFO("jfr-gz-writer: fallback: %s -> %s (%lld B)", jfr_path, out_path,
            (long long)st.st_size);
    int fd = open(jfr_path, O_RDONLY);
    if (fd < 0) {
        HP_ERR("jfr-gz-writer: fallback: open(%s): %s", jfr_path, strerror(errno));
        return false;
    }
    CompressTask task;
    task.cw_fd_ptr = nullptr;
    task.dup_fd = fd;
    snprintf(task.jfr_path, sizeof(task.jfr_path), "%s", jfr_path);
    snprintf(task.out_path, sizeof(task.out_path), "%s", out_path);
    int before = g_total_chunks;
    compress_chunk(&task);
    return g_total_chunks > before;
}

// Compress the largest .jfr file in `dir` (the final chunk is the biggest).
static bool scan_jfr_dir(const char* dir) {
    DIR* d = opendir(dir);
    if (!d) return false;
    char best[MAXPATHLEN] = {};
    off_t best_size = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (!ends_with(ent->d_name, ".jfr")) continue;
        char full[2 * MAXPATHLEN];
        snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || st.st_size < 4) continue;
        if (st.st_size > best_size && strlen(full) < sizeof(best)) {
            best_size = st.st_size;
            snprintf(best, sizeof(best), "%s", full);
        }
    }
    closedir(d);
    if (!best[0]) return false;
    char out_path[MAXPATHLEN];
    make_out_path(best, out_path, sizeof(out_path));
    return compress_file(best, out_path);
}

// The default JFR repository is "<tmpdir>/<timestamp>_<PID>".
static bool scan_tmpdir_for_jfr() {
    char pid_sfx[32];
    snprintf(pid_sfx, sizeof(pid_sfx), "_%d", (int)getpid());
    const char* bases[] = {getenv("TMPDIR"), "/tmp", "/private/tmp"};
    for (const char* base : bases) {
        if (!base || !base[0]) continue;
        char b[MAXPATHLEN];
        snprintf(b, sizeof(b), "%s", base);
        size_t bl = strlen(b);
        if (bl > 1 && b[bl - 1] == '/') b[bl - 1] = '\0';
        DIR* d = opendir(b);
        if (!d) continue;
        struct dirent* ent;
        bool found = false;
        while (!found && (ent = readdir(d)) != nullptr) {
            if (!ends_with(ent->d_name, pid_sfx)) continue;
            char sub[2 * MAXPATHLEN];
            snprintf(sub, sizeof(sub), "%s/%s", b, ent->d_name);
            struct stat st;
            if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) found = scan_jfr_dir(sub);
        }
        closedir(d);
        if (found) return true;
    }
    return false;
}

// output=X.gz / X.zst → X (the filename= JFR wrote), or "" if not applicable.
static bool raw_path_for_output(char* raw, size_t rawlen) {
    if (!g_output_path[0]) return false;
    for (const char* sfx : {".gz", ".zst"}) {
        if (ends_with(g_output_path, sfx)) {
            snprintf(raw, rawlen, "%s", g_output_path);
            raw[strlen(raw) - strlen(sfx)] = '\0';
            return true;
        }
    }
    return false;
}

static void fallback_compress() {
    if (scan_tmpdir_for_jfr()) return;
    char raw[MAXPATHLEN];
    if (raw_path_for_output(raw, sizeof(raw)) && compress_file(raw, g_output_path)) return;
    HP_ERR("jfr-gz-writer: fallback: no JFR chunk found — output will be empty");
}

// ── install / uninstall ───────────────────────────────────────────────────────

static void install() {
    g_stop.store(false, std::memory_order_relaxed);

    // JfrChunkWriter::close() — single zero-arg overload, verified in the
    // libjvm symbol table.
    if (g_patch_cw_close._init(HP_FN(JfrChunkWriter, close), hooked_cw_close)) {
        g_orig_cw_close = g_patch_cw_close.orig;
        HP_INFO("jfr-gz-writer: JfrChunkWriter::close hooked");
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrChunkWriter::close — compression may miss final "
               "chunk");
    }

    if (g_patch_write._init(JFR_SAFEPOINT_WRITE_DOIT, hooked_write_doit)) {
        g_orig_write_doit = g_patch_write.orig;
        HP_INFO("jfr-gz-writer: JfrSafepointWriteVMOperation::doit hooked");
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointWriteVMOperation::doit");
    }

    if (g_patch_clear._init(JFR_SAFEPOINT_CLEAR_DOIT, hooked_clear_doit)) {
        g_orig_clear_doit = g_patch_clear.orig;
        HP_INFO("jfr-gz-writer: JfrSafepointClearVMOperation::doit hooked");
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointClearVMOperation::doit");
    }

    HP_INFO("jfr-gz-writer: installed");
}

// VMDeath and Agent_OnUnload both land here; only the first call does work.
static std::atomic<bool> g_uninstalled{false};

static void uninstall() {
    if (g_uninstalled.exchange(true)) return;
    g_stop.store(true, std::memory_order_release);
    pthread_mutex_lock(&g_queue_mu);
    g_queue_sig = true;
    pthread_cond_signal(&g_queue_cv);
    pthread_mutex_unlock(&g_queue_mu);
    if (g_compress_tid != 0) {
        pthread_join(g_compress_tid, nullptr); // drains the queue first
        g_compress_tid = 0;
    }
    g_patch_cw_close.revert();
    g_patch_write.revert();
    g_patch_clear.revert();
    g_orig_cw_close = nullptr;
    g_orig_write_doit = nullptr;
    g_orig_clear_doit = nullptr;

    if (g_total_chunks == 0) fallback_compress();

    if (g_total_chunks > 0) {
        double ratio = g_total_raw_bytes > 0
                           ? (double)g_total_cmp_bytes / (double)g_total_raw_bytes * 100.0
                           : 0.0;
        HP_INFO("jfr-gz-writer: session total — %d chunks, %lld → %lld B, %.1f%% (%.1f%% saved)",
                g_total_chunks, g_total_raw_bytes, g_total_cmp_bytes, ratio, 100.0 - ratio);
        // Only the compressed output should remain: drop JFR's own filename=
        // copy when it is output= minus the .gz/.zst suffix.
        char raw[MAXPATHLEN];
        struct stat st;
        if (raw_path_for_output(raw, sizeof(raw)) && stat(raw, &st) == 0) {
            HP_INFO("jfr-gz-writer: removing raw JFR output: %s", raw);
            unlink(raw);
        }
    }
    HP_INFO("jfr-gz-writer: uninstalled");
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

        if (has_token(options, "compress=", "zstdmax"))
            g_compress = Compress::ZSTDMAX;
        else if (has_token(options, "compress=", "zstd"))
            g_compress = Compress::ZSTD;
        else if (has_token(options, "compress=", "gz9"))
            g_compress = Compress::GZ9;
        else if (has_token(options, "compress=", "gz"))
            g_compress = Compress::GZ;

        if (parse_option(options, "level=", val, sizeof(val))) {
            g_zstd_level = atoi(val);
            HP_INFO("jfr-gz-writer: zstd level = %d", g_zstd_level);
        }

        const char* cname;
        switch (g_compress) {
        case Compress::ZSTD:
            cname = "zstd";
            break;
        case Compress::ZSTDMAX:
            cname = "zstdmax";
            break;
        case Compress::GZ9:
            cname = "gz9";
            break;
        default:
            cname = "gz";
            break;
        }
        HP_INFO("jfr-gz-writer: compress = %s", cname);
    }

    // JfrRepository::chunkwriter() — single zero-arg overload, verified in
    // the libjvm symbol table, so HP_FN is unambiguous.
    g_chunkwriter_fn = (chunkwriter_fn)hp::find_fn_by_demangled(HP_FN(JfrRepository, chunkwriter));
    if (!g_chunkwriter_fn)
        HP_INFO("jfr-gz-writer: JfrRepository::chunkwriter not found — relying on the close hook");

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("jfr-gz-writer: GetEnv failed");
        return JNI_ERR;
    }
    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "jfr-gz-writer", cbs, {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    HP_INFO("jfr-gz-writer: loaded");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
