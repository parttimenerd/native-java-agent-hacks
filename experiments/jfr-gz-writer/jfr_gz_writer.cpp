/*
 * jfr-gz-writer — intercepts JFR chunk flushes and writes gzip-compressed
 * recordings to <path>.jfr.gz; the uncompressed .jfr file never hits disk.
 *
 * Technique:
 *   Hook JfrSafepointWriteVMOperation::doit (vtable slot 0) via hp::VtablePatch.
 *   Hook JfrSafepointClearVMOperation::doit (vtable slot 0) via hp::VtablePatch.
 *
 *   On Write::doit():
 *     1. Navigate: this→service (+16)→storage (+32)→JfrChunkWriter (+32)
 *     2. Read current fd at JfrChunkWriter+72
 *     3. Open an anonymous fd (mkstemp + unlink — file unlinked immediately)
 *     4. Swap [JfrChunkWriter+72] with the memfd
 *     5. Call original doit — JFR flushes pending data to the memfd
 *     6. Read memfd contents into a temporary buffer
 *     7. gzwrite buffer to per-recording gzFile (opened lazily from path at
 *        JfrChunkWriter+80 = JfrChunk* → path())
 *     8. Reset memfd to beginning (for next flush)
 *
 *   On Clear::doit():
 *     1. Call original doit — JFR closes/reopens its chunk file on the memfd
 *     2. gzclose() the current gzFile
 *     3. Restore the original fd (or re-open the original path discarded)
 *     4. Clear per-recording state
 *
 * JfrChunkWriter layout verified by disassembly of SapMachine 25 aarch64:
 *   +0:  char*    buf_base
 *   +8:  char*    buf_cur
 *   +72: int      fd          ← swapped with memfd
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
#include <fcntl.h>
#include <unistd.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <mutex>
#include <vector>

// ── Verified struct offsets (SapMachine 25 aarch64, disassembly-confirmed) ───

static constexpr int CW_OFFSET_FD           = 72;  // JfrChunkWriter: int fd
static constexpr int CW_OFFSET_CHUNK_PTR    = 80;  // JfrChunkWriter: JfrChunk*
static constexpr int SERVICE_OFFSET_STORAGE = 32;  // JfrRecorderService: JfrStorage*
static constexpr int STORAGE_OFFSET_CW      = 32;  // JfrStorage: JfrChunkWriter*
static constexpr int THIS_OFFSET_SERVICE    = 16;  // JfrSafepointWriteVMOperation: service ptr

// ── JfrChunk::path() function pointer ────────────────────────────────────────

using chunk_path_fn = const char* (*)(void* chunk);
static chunk_path_fn g_chunk_path = nullptr;

// ── Per-recording state ───────────────────────────────────────────────────────

static std::mutex  g_state_mu;
static gzFile      g_gz      = nullptr;  // current open .jfr.gz file
static std::string g_gz_path;            // path of current .jfr.gz
static int         g_orig_fd = -1;       // original JFR fd (before our swap)
static int         g_mem_fd  = -1;       // anonymous in-memory fd

// ── Anonymous fd (mkstemp + unlink — regular file, never persists on disk) ───

static int make_anon_fd() {
    // mkstemp creates a regular temp file; we unlink it immediately so it
    // never persists on disk, but the fd remains valid and supports both
    // write() and pwrite() — unlike shm_open fds on macOS.
    char tmpl[] = "/tmp/jfr-gz-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    unlink(tmpl);
    return fd;
}

// ── Navigate from doit 'this' → JfrChunkWriter* ──────────────────────────────

static void* get_chunk_writer(void* op_this) {
    void* service      = *(void**)((uint8_t*)op_this + THIS_OFFSET_SERVICE);
    if (!service) return nullptr;
    void* storage      = *(void**)((uint8_t*)service + SERVICE_OFFSET_STORAGE);
    if (!storage) return nullptr;
    void* chunk_writer = *(void**)((uint8_t*)storage + STORAGE_OFFSET_CW);
    return chunk_writer;
}

// ── Lazy gzFile open (derives .jfr.gz path from JfrChunk::path()) ────────────

static gzFile ensure_gz_open(void* chunk_writer) {
    if (g_gz) return g_gz;
    if (!chunk_writer || !g_chunk_path) return nullptr;

    void* chunk = *(void**)((uint8_t*)chunk_writer + CW_OFFSET_CHUNK_PTR);
    if (!chunk) return nullptr;
    const char* jfr_path = g_chunk_path(chunk);
    if (!jfr_path || !*jfr_path) return nullptr;

    g_gz_path = std::string(jfr_path) + ".gz";
    g_gz = gzopen(g_gz_path.c_str(), "wb");
    if (!g_gz) {
        HP_ERR("jfr-gz-writer: gzopen(%s) failed", g_gz_path.c_str());
        return nullptr;
    }
    HP_INFO("jfr-gz-writer: opened %s", g_gz_path.c_str());
    return g_gz;
}

// ── Drain memfd → gzFile ─────────────────────────────────────────────────────

static void drain_memfd_to_gz(gzFile gz) {
    if (g_mem_fd < 0 || !gz) return;

    off_t extent = lseek(g_mem_fd, 0, SEEK_END);
    if (extent <= 0) return;
    lseek(g_mem_fd, 0, SEEK_SET);
    std::vector<char> buf((size_t)extent);
    ssize_t got = read(g_mem_fd, buf.data(), (size_t)extent);
    if (got > 0)
        gzwrite(gz, buf.data(), (unsigned)got);

    // Reset memfd for next flush (truncate to 0; grows on next write).
    ftruncate(g_mem_fd, 0);
}

// ── Hook functions ────────────────────────────────────────────────────────────

using doit_fn = void (*)(void* self);

static doit_fn g_orig_write_doit = nullptr;
static doit_fn g_orig_clear_doit = nullptr;

static hp::VtablePatch g_patch_write;
static hp::VtablePatch g_patch_clear;

static void hooked_write_doit(void* self) {
    std::lock_guard<std::mutex> lk(g_state_mu);

    void* cw = get_chunk_writer(self);
    if (!cw) {
        if (g_orig_write_doit) g_orig_write_doit(self);
        return;
    }

    int*     fd_ptr     = (int*)    ((uint8_t*)cw + CW_OFFSET_FD);

    if (g_mem_fd < 0) {
        g_mem_fd = make_anon_fd();
        if (g_mem_fd < 0) {
            HP_ERR("jfr-gz-writer: make_anon_fd failed, passthrough");
            if (g_orig_write_doit) g_orig_write_doit(self);
            return;
        }
    }

    // Save original fd; redirect writes to memfd.
    if (g_orig_fd < 0) g_orig_fd = *fd_ptr;
    *fd_ptr = g_mem_fd;

    if (g_orig_write_doit) g_orig_write_doit(self);

    // Restore original fd.
    *fd_ptr = g_orig_fd;

    gzFile gz = ensure_gz_open(cw);
    if (gz) drain_memfd_to_gz(gz);
}

static void hooked_clear_doit(void* self) {
    std::lock_guard<std::mutex> lk(g_state_mu);

    void* cw = get_chunk_writer(self);
    int* fd_ptr = cw ? (int*)((uint8_t*)cw + CW_OFFSET_FD) : nullptr;

    // Redirect final write (chunk footer/size) to memfd so it's captured in gz.
    if (fd_ptr && g_mem_fd >= 0) {
        if (g_orig_fd < 0) g_orig_fd = *fd_ptr;
        *fd_ptr = g_mem_fd;
    }

    if (g_orig_clear_doit) g_orig_clear_doit(self);

    // Restore fd before draining.
    if (fd_ptr && g_orig_fd >= 0) *fd_ptr = g_orig_fd;

    // Drain any final bytes to gz, then close.
    if (g_gz) {
        drain_memfd_to_gz(g_gz);
        gzclose(g_gz);
        HP_INFO("jfr-gz-writer: finalised %s", g_gz_path.c_str());
        g_gz = nullptr;
        g_gz_path.clear();
    }

    if (g_mem_fd >= 0) {
        close(g_mem_fd);
        g_mem_fd = -1;
    }
    g_orig_fd = -1;
}

// ── install / uninstall ───────────────────────────────────────────────────────

static void install() {
    bool ok = false;
    if (g_patch_write.apply("libjvm",
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.vtable_sym,
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.expected_slot,
                             (void*)hooked_write_doit)) {
        g_orig_write_doit = (doit_fn)g_patch_write.orig_fn;
        HP_INFO("jfr-gz-writer: JfrSafepointWriteVMOperation::doit hooked");
        ok = true;
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointWriteVMOperation::doit");
    }

    if (g_patch_clear.apply("libjvm",
                             hp::slots::JFR_SAFEPOINT_CLEAR_DOIT.vtable_sym,
                             hp::slots::JFR_SAFEPOINT_CLEAR_DOIT.expected_slot,
                             (void*)hooked_clear_doit)) {
        g_orig_clear_doit = (doit_fn)g_patch_clear.orig_fn;
        HP_INFO("jfr-gz-writer: JfrSafepointClearVMOperation::doit hooked");
        ok = true;
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointClearVMOperation::doit");
    }

    if (ok) HP_INFO("jfr-gz-writer: installed");
}

static void uninstall() {
    {
        std::lock_guard<std::mutex> lk(g_state_mu);
        if (g_gz) {
            gzclose(g_gz);
            g_gz = nullptr;
        }
        if (g_mem_fd >= 0) {
            close(g_mem_fd);
            g_mem_fd = -1;
        }
        g_orig_fd = -1;
    }
    g_patch_write.revert();
    g_patch_clear.revert();
    g_orig_write_doit = g_orig_clear_doit = nullptr;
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

    g_chunk_path = (chunk_path_fn)hp::find_symbol("libjvm", "__ZNK8JfrChunk4pathEv");
    if (!g_chunk_path)
        HP_INFO("jfr-gz-writer: JfrChunk::path not found — gz path may be unknown");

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
