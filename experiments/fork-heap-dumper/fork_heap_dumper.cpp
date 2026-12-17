/*
 * fork-heap-dumper — heap dumps written by a fork()ed copy of the JVM.
 *
 * Every heap dump (jcmd GC.heap_dump, jmap -dump, HotSpotDiagnosticMXBean,
 * -XX:+HeapDumpOnOutOfMemoryError) runs as VM_HeapDumper at a safepoint.  The
 * agent hooks its doit() and forks there.  The application pauses for the
 * fork only; the child — a copy-on-write snapshot frozen at that safepoint —
 * writes the dump and exits.
 *
 *   java -agentpath:libfork_heap_dumper.so -jar app.jar
 *   jcmd <pid> GC.heap_dump /tmp/app.hprof    # returns at once
 *   # /tmp/app.hprof appears when complete (it is /tmp/app.hprof.part before)
 *
 * In VM_HeapDumper::doit (VM thread, at a safepoint):
 *
 *   parent  1. find the output file HeapDumper opened just before (the only
 *              empty, write-only, non-append regular file) and rename it to
 *              <path>.part
 *           2. fork()
 *           3. point the parent's file descriptor at /dev/null and return
 *              without dumping.  HotSpot then finishes an empty dump: its
 *              9-byte end record goes to /dev/null and jcmd reports success.
 *           4. a reaper thread waits for the child and logs the result;
 *              VMDeath waits for in-flight children (they die with the JVM).
 *
 *   child   1. patch the heap object's vtable (the child's private copy) so
 *              safepoint_workers() returns no workers and
 *              collect_as_vm_thread() does nothing — the GC worker threads do
 *              not exist in the child, so the dump runs single-threaded and
 *              without a GC before it
 *           2. run the original doit(): header, classes, threads, heap
 *           3. do what DumpMerger does in the parent: append the segment file
 *              <path>.p0 (JDK 25; newer JDKs write a single-threaded dump
 *              directly) and the HEAP_DUMP_END record
 *           4. rename <path>.part to <path> and _exit() — no JVM shutdown
 *
 * Memory: copy-on-write.  A page is copied when the parent writes it while
 * the child still maps it; the child keeps the old page.  So the child's
 * private memory plus its page tables is the extra RAM the dump costs
 * (Linux; see measure_memory).  The child measures itself just before it
 * exits and reports through a pipe; the reaper logs it as extra_mem_mb.
 *
 * Options: timeout=<seconds> (default 600): kill a child that hangs.
 *
 * Verified on: SapMachine 25, 26, 27 aarch64 macOS; Temurin 25 x86_64 Linux.
 */

#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

// The heap's virtual methods replaced in the child.  One implementation per
// collector; the live heap object's vtable is scanned for the one it uses.
// WorkerThreads* <Heap>::safepoint_workers()
HP_MANGLE(CH_SAFEPOINT_WORKERS, "__ZN13CollectedHeap17safepoint_workersEv");
HP_MANGLE(G1_SAFEPOINT_WORKERS, "__ZN15G1CollectedHeap17safepoint_workersEv");
HP_MANGLE(PS_SAFEPOINT_WORKERS, "__ZN20ParallelScavengeHeap17safepoint_workersEv");
HP_MANGLE(Z_SAFEPOINT_WORKERS, "__ZN14ZCollectedHeap17safepoint_workersEv");
HP_MANGLE(SH_SAFEPOINT_WORKERS, "__ZN14ShenandoahHeap17safepoint_workersEv");
// void <Heap>::collect_as_vm_thread(GCCause::Cause)
HP_MANGLE(CH_COLLECT_AS_VM_THREAD, "__ZN13CollectedHeap20collect_as_vm_threadEN7GCCause5CauseE");
HP_MANGLE(Z_COLLECT_AS_VM_THREAD, "__ZN14ZCollectedHeap20collect_as_vm_threadEN7GCCause5CauseE");
HP_MANGLE(SH_COLLECT_AS_VM_THREAD, "__ZN14ShenandoahHeap20collect_as_vm_threadEN7GCCause5CauseE");

static constexpr const char* kAgent = "fork-heap-dumper";
static hp::AgentContext g_ctx(kAgent);
static jvmtiEnv* g_jvmti = nullptr;

using doit_fn_t = void (*)(void* vm_op);
static doit_fn_t g_orig_doit = nullptr;

// Set up once at VMInit, read-only afterwards (also in children).
static struct {
    int timeout_s = 600;
    void** heap_vtable = nullptr; // vptr of Universe::_collectedHeap
    int slot_workers = -1;        // safepoint_workers()
    int slot_collect = -1;        // collect_as_vm_thread()
    unsigned char end_gz[64];     // HEAP_DUMP_END as a gzip member, for -gz dumps
    size_t end_gz_len = 0;
} g_cfg;

static std::atomic<bool> g_ready{false}; // fork dumps enabled
static std::atomic<bool> g_cleanup_done{false};
static std::atomic<int> g_in_flight{0}; // forked dumps whose reaper has not finished
static bool g_in_child = false;         // set in a forked child only

// HPROF_HEAP_DUMP_END: tag 0x2C, u4 time 0, u4 length 0.
static const unsigned char kHeapDumpEnd[9] = {0x2C, 0, 0, 0, 0, 0, 0, 0, 0};

static int64_t now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static bool write_all(int fd, const void* buf, size_t len) {
    const char* p = (const char*)buf;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += w;
        len -= (size_t)w;
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Memory accounting
// ─────────────────────────────────────────────────────────────────────────────

// Extra memory caused by the fork, in KiB (Linux; -1 elsewhere).
//
// After fork() every page is shared.  When the parent writes a page the child
// still maps, the kernel gives the parent a copy and the old page stays with
// the child alone; when the child writes (dump buffers), the child gets the
// copy.  Either way the page becomes private to the child.  So the child's
// private memory (Private_Clean + Private_Dirty in smaps_rollup) is exactly
// the RAM the dump costs on top of the application, plus the child's page
// tables (VmPTE), which fork() allocates.  Both only grow while the child
// runs, so the value just before it exits is the peak.
struct ChildMemory {
    long private_kb = -1;
    long page_tables_kb = -1;
    long total_kb() const {
        return private_kb < 0 ? -1 : private_kb + (page_tables_kb > 0 ? page_tables_kb : 0);
    }
};

// What the child sends the parent just before it exits.
struct ChildReport {
    ChildMemory memory;
    long long file_bytes = -1;
};

#ifdef __linux__
static long proc_field_kb(const char* file, const char* field) {
    FILE* f = fopen(file, "r");
    if (!f) return -1;
    char line[256];
    long sum = -1, kb;
    const size_t n = strlen(field);
    while (fgets(line, sizeof(line), f))
        if (strncmp(line, field, n) == 0 && sscanf(line + n, " %ld kB", &kb) == 1)
            sum = (sum < 0 ? 0 : sum) + kb;
    fclose(f);
    return sum;
}
#endif

static ChildMemory measure_memory(const char* proc_dir) { // "/proc/<pid>" or "/proc/self"
    ChildMemory m;
#ifdef __linux__
    char file[64];
    snprintf(file, sizeof(file), "%s/smaps_rollup", proc_dir);
    long clean = proc_field_kb(file, "Private_Clean:");
    long dirty = proc_field_kb(file, "Private_Dirty:");
    if (clean >= 0 && dirty >= 0) m.private_kb = clean + dirty;
    snprintf(file, sizeof(file), "%s/status", proc_dir);
    m.page_tables_kb = proc_field_kb(file, "VmPTE:");
#else
    (void)proc_dir;
#endif
    return m;
}

// ─────────────────────────────────────────────────────────────────────────────
// Child: write the dump, exit
// ─────────────────────────────────────────────────────────────────────────────

static void* no_workers(void* /*heap*/) {
    return nullptr;
}
static void no_gc(void* /*heap*/, int /*cause*/) {}

// Writes into the child's private copy of the vtable: the parent is not
// affected.  No symbol lookups here — those were done at VMInit.
static bool make_heap_single_threaded() {
    void** workers = &g_cfg.heap_vtable[g_cfg.slot_workers];
    void** collect = &g_cfg.heap_vtable[g_cfg.slot_collect];
    if (!hp::make_writable(workers, sizeof(void*)) || !hp::make_writable(collect, sizeof(void*)))
        return false;
    *workers = (void*)no_workers;
    *collect = (void*)no_gc;
    return true;
}

static bool is_gzip_file(const char* path) {
    unsigned char magic[2] = {0, 0};
    int fd = open(path, O_RDONLY); // the dump writer's own fd is write-only
    if (fd < 0) return false;
    bool gz = pread(fd, magic, 2, 0) == 2 && magic[0] == 0x1f && magic[1] == 0x8b;
    close(fd);
    return gz;
}

// Append <path>.p0 if HotSpot wrote one, then HEAP_DUMP_END.
static bool finish_dump_file(int fd, const char* path, const char* part) {
    if (lseek(fd, 0, SEEK_END) < 0) return false;
    char segment[PATH_MAX + 8];
    snprintf(segment, sizeof(segment), "%s.p0", path);
    int seg_fd = open(segment, O_RDONLY);
    if (seg_fd >= 0) {
        static char buf[1 << 16];
        ssize_t r;
        bool ok = true;
        while (ok && (r = read(seg_fd, buf, sizeof(buf))) > 0)
            ok = write_all(fd, buf, (size_t)r);
        close(seg_fd);
        unlink(segment);
        if (!ok) return false;
    } else if (errno != ENOENT) {
        return false;
    }
    if (is_gzip_file(part))
        return g_cfg.end_gz_len > 0 && write_all(fd, g_cfg.end_gz, g_cfg.end_gz_len);
    return write_all(fd, kHeapDumpEnd, sizeof(kHeapDumpEnd));
}

[[noreturn]] static void run_child(void* vm_op, int fd, const char* path, const char* part,
                                   int report_fd) {
    g_in_child = true;
#ifdef __linux__
    prctl(PR_SET_PDEATHSIG, SIGKILL); // die with the parent JVM
#endif
    setpriority(PRIO_PROCESS, 0, 10); // leave the CPUs to the application
    if (!make_heap_single_threaded()) _exit(4);

    g_orig_doit(vm_op);

    bool ok = finish_dump_file(fd, path, part) && fsync(fd) == 0;
    close(fd);
    if (ok && strcmp(part, path) != 0) ok = rename(part, path) == 0;
    ChildReport report{measure_memory("/proc/self"), -1};
    struct stat st;
    if (ok && stat(path, &st) == 0) report.file_bytes = (long long)st.st_size;
    (void)!write(report_fd, &report, sizeof(report));
    if (!ok) fprintf(stderr, "[%s child] finishing %s failed: %s\n", kAgent, path, strerror(errno));
    _exit(ok ? 0 : 3);
}

// ─────────────────────────────────────────────────────────────────────────────
// Parent: reaper thread — wait for the child, log the result
// ─────────────────────────────────────────────────────────────────────────────

struct DumpJob {
    pid_t child;
    int64_t start_ns;
    double fork_ms;
    int report_fd; // read end of the pipe the child reports its memory on
    char path[PATH_MAX];
    char part[PATH_MAX + 8];
};

static void* reap_child(void* arg) {
    DumpJob* job = (DumpJob*)arg;
    const int64_t deadline = job->start_ns + (int64_t)g_cfg.timeout_s * 1000000000LL;
    ChildMemory peak; // sampled by the parent: a fallback if the child dies early
    int64_t next_sample = 0;
    int status = 0;
    pid_t r;
    while ((r = waitpid(job->child, &status, WNOHANG)) == 0 && now_ns() < deadline) {
        if (now_ns() >= next_sample) {
            char dir[32];
            snprintf(dir, sizeof(dir), "/proc/%d", (int)job->child);
            ChildMemory m = measure_memory(dir);
            if (m.total_kb() > peak.total_kb()) peak = m;
            next_sample = now_ns() + 250000000LL; // 4x per second
        }
        usleep(5000);
    }
    const bool timed_out = r == 0;
    if (timed_out) {
        kill(job->child, SIGKILL);
        waitpid(job->child, &status, 0);
    }
    const double dump_ms = (now_ns() - job->start_ns) / 1e6;
    // The child's own report, sent just before _exit().  Success is decided
    // by its exit status and report, not by the file: whoever asked for the
    // dump may already have moved or deleted it.
    ChildReport report;
    const bool reported = read(job->report_fd, &report, sizeof(report)) == (ssize_t)sizeof(report);
    close(job->report_fd);
    if (reported && report.memory.total_kb() > peak.total_kb()) peak = report.memory;

    if (!timed_out && WIFEXITED(status) && WEXITSTATUS(status) == 0 && reported) {
        char mem[96] = "";
        if (peak.total_kb() >= 0)
            snprintf(mem, sizeof(mem), " extra_mem_mb=%ld (private_mb=%ld page_tables_mb=%ld)",
                     peak.total_kb() / 1024, peak.private_kb / 1024, peak.page_tables_kb / 1024);
        HP_INFO("%s: complete path=%s bytes=%lld fork_ms=%.2f dump_ms=%.1f child_pid=%d%s", kAgent,
                job->path, report.file_bytes, job->fork_ms, dump_ms, (int)job->child, mem);
    } else {
        char segment[PATH_MAX + 8];
        snprintf(segment, sizeof(segment), "%s.p0", job->path);
        unlink(segment);
        unlink(job->part);
        HP_ERR("%s: FAILED path=%s child %d %s (status %d) after %.1f ms", kAgent, job->path,
               (int)job->child, timed_out ? "timed out" : "failed", status, dump_ms);
    }
    free(job);
    g_in_flight.fetch_sub(1, std::memory_order_release);
    return nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
// Parent: the hook (VM thread, at a safepoint)
// ─────────────────────────────────────────────────────────────────────────────

static bool path_of_fd(int fd, char* out, size_t n) {
#ifdef __APPLE__
    char buf[PATH_MAX];
    if (fcntl(fd, F_GETPATH, buf) != 0) return false;
    snprintf(out, n, "%s", buf);
    return true;
#else
    char link[64];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t r = readlink(link, out, n - 1);
    if (r <= 0) return false;
    out[r] = '\0';
    return true;
#endif
}

// HeapDumper creates the output file just before the VM operation and writes
// the first bytes inside it, so here it is an empty, write-only regular file.
// Applications can hold other such files (neo4j does), so among those the
// most recently changed one wins — if it is unique and less than a minute
// old.  Returns its fd, or -1 (the dump then runs in-process).
static int find_dump_file(char* path, size_t n) {
    int found = -1;
    struct timespec newest = {0, 0};
    bool tie = false;
    for (int fd = 3; fd < 4096; fd++) {
        int flags = fcntl(fd, F_GETFL);
        if (flags < 0 || (flags & O_ACCMODE) != O_WRONLY || (flags & O_APPEND)) continue;
        struct stat st;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size != 0) continue;
#ifdef __APPLE__
        const struct timespec changed = st.st_ctimespec;
#else
        const struct timespec changed = st.st_ctim;
#endif
        const int cmp = changed.tv_sec != newest.tv_sec ? (changed.tv_sec > newest.tv_sec ? 1 : -1)
                        : changed.tv_nsec != newest.tv_nsec
                            ? (changed.tv_nsec > newest.tv_nsec ? 1 : -1)
                            : 0;
        if (found < 0 || cmp > 0) {
            found = fd;
            newest = changed;
            tie = false;
        } else if (cmp == 0) {
            tie = true;
        }
    }
    if (found < 0 || tie || time(nullptr) - newest.tv_sec > 60) return -1;
    return path_of_fd(found, path, n) ? found : -1;
}

// Returns false when the dump must run normally, in this process.
static bool fork_dump(void* vm_op) {
    DumpJob* job = (DumpJob*)calloc(1, sizeof(DumpJob));
    if (!job) return false;
    int fd = find_dump_file(job->path, sizeof(job->path));
    int devnull = fd >= 0 ? open("/dev/null", O_WRONLY) : -1;
    if (devnull < 0) {
        HP_ERR("%s: dump file not identified — dumping in-process", kAgent);
        free(job);
        return false;
    }
    snprintf(job->part, sizeof(job->part), "%s.part", job->path);
    if (rename(job->path, job->part) != 0) snprintf(job->part, sizeof(job->part), "%s", job->path);

    int report[2];
    if (pipe(report) != 0) report[0] = report[1] = -1;

    job->start_ns = now_ns();
    pid_t pid = fork();
    if (pid == 0) {
        if (report[0] >= 0) close(report[0]);
        run_child(vm_op, fd, job->path, job->part, report[1]);
    }
    job->fork_ms = (now_ns() - job->start_ns) / 1e6;
    if (report[1] >= 0) close(report[1]);
    job->report_fd = report[0];

    if (pid < 0) {
        HP_ERR("%s: fork failed: %s — dumping in-process", kAgent, strerror(errno));
        if (report[0] >= 0) close(report[0]);
        close(devnull);
        rename(job->part, job->path);
        free(job);
        return false;
    }
    dup2(devnull, fd); // HotSpot's remaining writes in this process go nowhere
    close(devnull);
    job->child = pid;
    HP_INFO("%s: forked child %d for %s (fork_ms=%.2f)", kAgent, (int)pid, job->path, job->fork_ms);
    g_in_flight.fetch_add(1, std::memory_order_acq_rel);
    pthread_t reaper;
    if (pthread_create(&reaper, nullptr, reap_child, job) == 0) {
        pthread_detach(reaper);
    } else {
        g_in_flight.fetch_sub(1, std::memory_order_acq_rel);
        free(job); // the child still writes the file; nobody logs it
    }
    return true;
}

static void replacement_doit(void* vm_op) {
    const bool fork_it = !g_in_child && g_ready.load(std::memory_order_acquire);
    if (!fork_it || !fork_dump(vm_op)) g_orig_doit(vm_op);
}

// ─────────────────────────────────────────────────────────────────────────────
// Setup
// ─────────────────────────────────────────────────────────────────────────────

static int find_heap_slot(const hp::MangledSymbol* impls, size_t n, const char* what) {
    for (size_t i = 0; i < n; i++) {
        void* fn = hp::find_symbol("libjvm", impls[i], true);
        int slot = fn ? hp::scan_vtable_base(g_cfg.heap_vtable, fn, 256, what) : -1;
        if (slot >= 0) return slot;
    }
    return -1;
}

static bool resolve_heap_slots() {
    void** heap = (void**)hp::find_symbol("libjvm", hp::syms::universe_collected_heap);
    if (!heap || !*heap) return false;
    g_cfg.heap_vtable = *(void***)*heap;
    static const hp::MangledSymbol workers[] = {G1_SAFEPOINT_WORKERS, PS_SAFEPOINT_WORKERS,
                                                Z_SAFEPOINT_WORKERS, SH_SAFEPOINT_WORKERS,
                                                CH_SAFEPOINT_WORKERS};
    static const hp::MangledSymbol collects[] = {Z_COLLECT_AS_VM_THREAD, SH_COLLECT_AS_VM_THREAD,
                                                 CH_COLLECT_AS_VM_THREAD};
    g_cfg.slot_workers = find_heap_slot(workers, 5, "<Heap>::safepoint_workers");
    g_cfg.slot_collect = find_heap_slot(collects, 3, "<Heap>::collect_as_vm_thread");
    return g_cfg.slot_workers >= 0 && g_cfg.slot_collect >= 0;
}

// Compress HEAP_DUMP_END once, before any fork (zlib allocates).
static void precompute_gzip_end_record() {
    z_stream z{};
    if (deflateInit2(&z, 1, Z_DEFLATED, 15 + 16 /* gzip */, 8, Z_DEFAULT_STRATEGY) != Z_OK) return;
    z.next_in = (Bytef*)kHeapDumpEnd;
    z.avail_in = sizeof(kHeapDumpEnd);
    z.next_out = g_cfg.end_gz;
    z.avail_out = sizeof(g_cfg.end_gz);
    if (deflate(&z, Z_FINISH) == Z_STREAM_END)
        g_cfg.end_gz_len = sizeof(g_cfg.end_gz) - z.avail_out;
    deflateEnd(&z);
}

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    precompute_gzip_end_record();
    if (!resolve_heap_slots()) {
        HP_ERR("%s: heap vtable slots not found — heap dumps stay in-process", kAgent);
        return;
    }
    g_ready.store(true, std::memory_order_release);
    HP_INFO("%s: heap dumps (jcmd, jmap, MXBean, OOME) are written by a forked child", kAgent);
}

static void cleanup_agent(const char* reason) {
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;
    g_ready.store(false, std::memory_order_release);
    // A child dies with the JVM (PR_SET_PDEATHSIG): let in-flight dumps finish.
    const int64_t deadline = now_ns() + (int64_t)g_cfg.timeout_s * 1000000000LL;
    if (g_in_flight.load(std::memory_order_acquire) > 0)
        HP_INFO("%s: waiting for %d heap dump(s) to finish", kAgent, g_in_flight.load());
    while (g_in_flight.load(std::memory_order_acquire) > 0 && now_ns() < deadline)
        usleep(10000);
    g_ctx.shutdown();
    HP_INFO("%s: reverted on %s", kAgent, reason);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup_agent("VMDeath");
}

static bool parse_options(const char* options) {
    if (!options) return true;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", options);
    char* save = nullptr;
    for (char* tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(nullptr, ",", &save)) {
        if (strncmp(tok, "timeout=", 8) == 0) {
            g_cfg.timeout_s = atoi(tok + 8);
        } else if (strncmp(tok, "loglevel=", 9) != 0) {
            HP_ERR("%s: unknown option '%s' (timeout=, loglevel=)", kAgent, tok);
            return false;
        }
    }
    if (g_cfg.timeout_s <= 0) {
        HP_ERR("%s: timeout must be positive", kAgent);
        return false;
    }
    return true;
}

static jint start_agent(JavaVM* vm, char* options, bool attached) {
    hp::g_log_level = hp::parse_log_level(options);
    if (!parse_options(options)) return JNI_ERR;
    g_cleanup_done.store(false, std::memory_order_relaxed);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& doit = g_ctx.patch_vtable(VM_HEAP_DUMPER_DOIT, (doit_fn_t)replacement_doit);
    g_orig_doit = doit.orig;
    if (!g_ctx.ok()) {
        HP_ERR("%s: patch failed (%.*s)", kAgent, (int)g_ctx.error_message().size(),
               g_ctx.error_message().data());
        g_ctx.shutdown();
        return JNI_ERR;
    }
    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    if (!hp::setup_events(g_jvmti, kAgent, cbs, {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;
    HP_INFO("%s: patched VM_HeapDumper::doit", kAgent);
    if (attached) cb_vm_init(g_jvmti, nullptr, nullptr); // VMInit has already happened
    return JNI_OK;
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    return start_agent(vm, options, false);
}

extern "C" JNIEXPORT jint JNICALL Agent_OnAttach(JavaVM* vm, char* options, void*) {
    return start_agent(vm, options, true);
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup_agent("Agent_OnUnload");
}
