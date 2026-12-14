/*
 * heap-dumper-sanitizer — zero every primitive-array element of a heap dump
 * on the fly, before the bytes reach the disk (or the gzip compressor).
 *
 * Policy (fixed): every PRIM_ARRAY_DUMP element byte becomes 0.  That covers
 * byte[]/char[]/int[]/long[]/… and therefore String contents (Strings are
 * byte[]-backed).  Kept as-is: instance and static scalar fields, object
 * references, array lengths, class/field/method names (UTF8 records), the
 * object graph.  Neither the live heap nor the written file is ever modified
 * after the fact — all work happens in the dump writer's output buffer.
 *
 * Data flow
 * ─────────
 *   jcmd GC.heap_dump ─► HeapDumpDCmd::execute      (vtable patch)  ┐ begin_session():
 *   MXBean.dumpHeap   ─► JMM DumpHeap0 table slot   (pointer patch) ├ claim the session,
 *   jmap / OOME / …   ─► VM_HeapDumper::doit         (vtable patch)  ┘ arm DumpWriter::flush
 *                                                                       (refuse if impossible)
 *   every DumpWriter::flush(this)  (main writer + one per parallel dump worker)
 *     └─ replacement_flush: learn this writer's buffer layout on its first
 *        flush, hprof::scan() the buffer with the writer's own HprofState,
 *        zero prim-array element spans in place, then call the original flush
 *   main writer flushes HEAP_DUMP_END
 *     └─ insert the 0xDE "HPROF-REDACT" marker record in front of it
 *   session end (request returned / HEAP_DUMP_END / output FileWriter destroyed)
 *     └─ finish_session(): disarm the flush hook, log counters, release claim
 *
 * Fail closed: when the flush hook cannot be installed the dump is refused
 * before the output file is created; when a writer's stream cannot be tracked
 * its buffer is zeroed wholesale (the dump becomes unusable but leaks
 * nothing).  Neither DumpWriter nor FileWriter is in gHotSpotVMStructs, so
 * their field layouts are discovered from live values (discover_layout),
 * never hard-coded.
 *
 * Files: hprof_scanner.h (resumable HPROF stream walker), memory_probe.h
 * (fault-free reads of guessed pointers), hprof_scanner_test.cpp (unit test).
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia, SapMachine 25 x86_64 Linux.
 */

#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "slots.h"
#include "hprof_scanner.h"
#include "memory_probe.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <string_view>
#include <sys/mman.h>
#include <unistd.h>

// JMM interface struct exported by libmanagement_ext:
HP_CSYM(jmm_management_ext_interface, "jmm_interface_management_ext");
// FileWriter (heapDumperCompression.hpp) — session-finalize hooks:
HP_MANGLE(FILEWRITER_VTABLE, "__ZTV10FileWriter");           // vtable for FileWriter
HP_MANGLE(FILEWRITER_DTOR_DELETING, "__ZN10FileWriterD0Ev"); // ~FileWriter() [deleting, D0]
HP_MANGLE(FILEWRITER_DTOR_COMPLETE, "__ZN10FileWriterD1Ev"); // ~FileWriter() [complete, D1]

static constexpr const char* kAgent = "heap-dumper-sanitizer";

// ─────────────────────────────────────────────────────────────────────────────
// Options
// ─────────────────────────────────────────────────────────────────────────────

struct SanitizerConfig {
    bool skip_marker = false; // do not add the 0xDE HPROF-REDACT record
};
static SanitizerConfig g_config;

static constexpr const char* kValidOptions = "skip_marker, verbose, quiet, trace";

// Comma-separated flags.  Unknown flags make Agent_OnLoad fail (JNI_ERR): a
// typo must not silently run the agent with a different configuration.
static bool parse_options(const char* options) {
    g_config = SanitizerConfig{};
    if (!options) return true;
    std::string_view input{options};
    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto option = input.substr(0, comma);
        if (option == "skip_marker") {
            g_config.skip_marker = true;
        } else if (option == "verbose" || option == "quiet" || option == "trace") {
            // log level — consumed by hp::parse_log_level
        } else if (!option.empty()) {
            HP_ERR("%s: unknown option '%.*s' (valid, comma-separated: %s)", kAgent,
                   static_cast<int>(option.size()), option.data(), kValidOptions);
            return false;
        }
        if (comma == std::string_view::npos) break;
        input.remove_prefix(comma + 1);
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Global state
// ─────────────────────────────────────────────────────────────────────────────

static hp::AgentContext g_ctx(kAgent);
static jvmtiEnv* g_jvmti = nullptr;

// DumpWriter::flush is patched only while a dump session runs, so it is not
// owned by g_ctx.
using flush_fn_t = void (*)(void*);
static hp::VtablePatch<flush_fn_t> g_flush_patch;
static flush_fn_t g_orig_flush = nullptr;

// Guards the writer table and the session fields marked "g_mutex".
static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;

// One heap-dump session at a time: the flush hook and its writer table are
// shared, so concurrent dumps would corrupt each other's stream state.
static std::atomic<bool> g_session_claimed{false};
static std::atomic<bool> g_flush_sanitizer_active{false};
// The session was opened by a request-level wrapper (jcmd / MXBean), which
// finishes it once the request returns.  Otherwise VM_HeapDumper::doit opened
// it on its own (jmap, OOME dumps, …) — a "deferred" session: the parallel
// dump merge and HEAP_DUMP_END happen after doit() returns, so the flush hook
// (or the output FileWriter's destructor) finishes it.
static std::atomic<bool> g_session_wrapped{false};
static bool g_session_deferred = false;            // g_mutex
static bool g_session_finished = false;            // g_mutex
static const void* g_output_file_writer = nullptr; // g_mutex: FileWriter of the dump file
static const char* g_refusal_reason = "";

// Per-session counters (reset at session start) …
static std::atomic<uint64_t> g_zeroed_arrays{0};
static std::atomic<uint64_t> g_zeroed_bytes{0};
static std::atomic<uint64_t> g_degraded_flushes{0}; // flushes zeroed wholesale (fail closed)
// … and process-wide totals, exposed to Demo.java via JNI.
static std::atomic<uint64_t> g_total_zeroed_arrays{0};
static std::atomic<uint64_t> g_total_zeroed_bytes{0};
static std::atomic<uint64_t> g_blocked_requests{0};
static std::atomic<bool> g_cleanup_done{false};

// ─────────────────────────────────────────────────────────────────────────────
// DumpWriter table and buffer-layout discovery
// ─────────────────────────────────────────────────────────────────────────────
// AbstractDumpWriter (src/hotspot/share/services/heapDumper.cpp) starts with
//     char* _buffer;  size_t _size;  size_t _pos;
// The agent never hard-codes those offsets.  On the first non-empty flush of
// every writer it looks for that shape among the object's fields:
//   _buffer : a pointer to a readable buffer of 64 KiB..32 MiB
//   _size   : the very next word — the buffer's capacity (matches the malloc
//             block size when that can be queried)
//   _pos    : the word after, 0 < _pos <= _size
// and accepts the triple only if buffer[0, _pos) parses as an HPROF stream in
// strict mode (anchored at the file header for the main writer, at a record
// tag for parallel dump workers).  gzip staging buffers have the same shape
// but never parse.  Exactly one triple must survive.  After the original
// flush ran, _pos must have been reset to 0 — a final confirmation.
//
// Each writer's stream is tracked from its first byte, so its first data
// flush must be seen; a writer whose layout cannot be established is
// "blinded": its buffers are zeroed wholesale on every flush.  The same
// happens to writers beyond the table capacity.

static constexpr size_t kScanStart = 8; // skip the vptr
static constexpr size_t kScanEnd = 192; // AbstractDumpWriter field span ceiling
static constexpr size_t kMinBufCap = 64 * 1024;
static constexpr size_t kMaxBufCap = 32 * 1024 * 1024;
// glibc's malloc_usable_size() may exceed the requested size a little.
static constexpr size_t kSizeSlop = 8192;
static constexpr size_t kMaxWriters = 128; // metadata writer + parallel dump workers

struct WriterLayout {
    int off_buffer = -1;
    int off_pos = -1;
    size_t cap = 0;
};

struct Writer {
    void* dw = nullptr;
    WriterLayout layout;
    hprof::HprofState hs;
    bool blinded = false;       // stream untrackable → zero wholesale
    bool pos_confirmed = false; // a flush reset _pos to 0
};
static Writer g_writers[kMaxWriters];  // g_mutex; pre-allocated (no malloc on the hot path)
static size_t g_writer_count = 0;      // g_mutex
static bool g_overflow_logged = false; // g_mutex
static bool g_blind_logged = false;    // g_mutex
// Layout of the first writer whose buffer parsed as HPROF this session.  All
// DumpWriters share one class layout, so it lets a writer whose own discovery
// failed still be zeroed wholesale.  Reset per session.
static WriterLayout g_known_layout; // g_mutex
// A writer's buffer could not be located at all, so its bytes cannot be
// zeroed: the dump's files are truncated when their FileWriters close.
static bool g_session_poisoned = false; // g_mutex
static bool g_poison_logged = false;    // g_mutex

// Test-only (HEAP_DUMPER_SANITIZER_TEST_FORCE_UNKNOWN_LAYOUT, read once at
// load): 1 = layout discovery fails for every writer, 2 = for every writer
// after the first one whose layout was found.
static int g_force_unknown_layout = 0;

static Writer* find_writer(void* dw) {
    for (size_t i = 0; i < g_writer_count; i++)
        if (g_writers[i].dw == dw) return &g_writers[i];
    return nullptr;
}

static Writer* add_writer(void* dw) {
    if (g_writer_count == kMaxWriters) return nullptr;
    Writer* w = &g_writers[g_writer_count++];
    *w = Writer{};
    w->dw = dw;
    return w;
}

// A candidate (_buffer, _size, _pos) triple starting at field offset `off`.
struct BufCand {
    int off;
    uint8_t* buf;
    size_t size;
    size_t pos;
};

static int collect_buf_cands(void* self, BufCand* out, int maxn) {
    int n = 0;
    for (size_t o = kScanStart; o + 3 * sizeof(void*) <= kScanEnd && n < maxn; o += sizeof(void*)) {
        uint8_t* buf = nullptr;
        size_t size = 0, pos = 0;
        if (!probe::read_field(self, o, &buf) || !probe::read_field(self, o + 8, &size) ||
            !probe::read_field(self, o + 16, &pos))
            continue;
        if (!probe::ptr_plausible(buf) || size < kMinBufCap || size > kMaxBufCap) continue;
        uint8_t first, last;
        if (!probe::safe_read(buf, &first, 1) || !probe::safe_read(buf + size - 1, &last, 1))
            continue;
        // With NMT on, os::malloc prepends a header and malloc_usable() is 0;
        // otherwise _size must match the allocation.
        size_t usable = probe::malloc_usable(buf);
        if (usable != 0 && (size > usable || usable - size >= kSizeSlop)) continue;
        out[n++] = BufCand{(int)o, buf, size, pos};
    }
    return n;
}

enum class Discovery { OK, EMPTY_FLUSH, INCONCLUSIVE };

// The writer's own _buffer triple is the first candidate in field order:
// AbstractDumpWriter declares it first, gzip staging buffers come later, and
// the scan window may run past the end of the object into a neighbouring
// DumpWriter (parallel dump workers are allocated back to back).
static Discovery discover_layout(void* self, WriterLayout* out) {
    if (g_force_unknown_layout == 1 ||
        (g_force_unknown_layout == 2 && g_known_layout.off_buffer >= 0)) {
        HP_ERR("%s: DumpWriter %p: layout discovery forced to fail (test hook)", kAgent, self);
        return Discovery::INCONCLUSIVE;
    }
    BufCand c;
    if (collect_buf_cands(self, &c, 1) == 0) {
        HP_ERR("%s: DumpWriter %p: no output buffer found", kAgent, self);
        return Discovery::INCONCLUSIVE;
    }
    *out = WriterLayout{c.off, c.off + 16, c.size};
    // Nothing buffered yet: the flush writes no bytes, so letting it through
    // is safe, and the stream still starts at a record boundary next time.
    if (c.pos == 0) return Discovery::EMPTY_FLUSH;
    bool parses = false;
    if (c.pos <= c.size) {
        hprof::HprofState trial;
        if (c.buf[0] != 'J') trial.state = hprof::PS::TOP_TAG; // worker streams
        hprof::NullSink null_sink;
        hprof::scan(trial, c.buf, c.buf + c.pos, null_sink, true /*strict*/);
        parses = !trial.bad;
    }
    if (parses) return Discovery::OK;
    HP_ERR("%s: DumpWriter %p: buffer at +0x%x (pos %zu of %zu) does not parse as HPROF", kAgent,
           self, c.off, c.pos, c.size);
    return Discovery::INCONCLUSIVE;
}

// Fail closed for a writer whose stream cannot be tracked: zero its whole
// buffer.  Caller holds g_mutex.
static void blind_flush(void* self, const WriterLayout& own_layout) {
    // A writer whose own buffer was never located borrows the class layout
    // learned from another writer; with no layout at all nothing can be
    // zeroed, so the session is poisoned and its files get truncated.
    const WriterLayout& layout = own_layout.off_buffer >= 0 ? own_layout : g_known_layout;
    bool zeroed = false;
    uint8_t* buf = nullptr;
    if (layout.off_buffer >= 0 && probe::read_field(self, (size_t)layout.off_buffer, &buf) &&
        buf != nullptr) {
        size_t cap = layout.cap;
        size_t live = 0; // _size sits right after _buffer; trust it only when plausible
        if (probe::read_field(self, (size_t)layout.off_buffer + sizeof(void*), &live) &&
            live >= kMinBufCap && live <= kMaxBufCap)
            cap = live;
        uint8_t last;
        if (cap != 0 && probe::safe_read(buf + cap - 1, &last, 1)) {
            memset(buf, 0, cap);
            zeroed = true;
        }
    }
    if (!zeroed) g_session_poisoned = true;
    g_degraded_flushes.fetch_add(1, std::memory_order_relaxed);
    if (!g_blind_logged) {
        g_blind_logged = true;
        HP_ERR("%s: cannot track a DumpWriter stream — zeroing its whole buffer (this dump "
               "will be unusable, but no array data leaks)",
               kAgent);
    }
    if (!zeroed && !g_poison_logged) {
        g_poison_logged = true;
        HP_ERR("%s: a DumpWriter's buffer could not be located, so it cannot be zeroed — the "
               "dump's files will be truncated to keep array data out of them",
               kAgent);
    }
}

// The main writer's FileWriter is the one whose path names an existing file
// (DumpWriter → FileWriter* → char* _path).  Remembered so the session can be
// finished when that FileWriter is destroyed.  Caller holds g_mutex.
static void remember_output_file_writer(void* dw) {
    static constexpr size_t kWriterSpan = 768;
    static constexpr size_t kFileWriterSpan = 5 * sizeof(void*);
    for (size_t o = kScanStart; o + sizeof(void*) <= kWriterSpan; o += sizeof(void*)) {
        const void* fw = nullptr;
        if (!probe::read_field(dw, o, &fw) || !probe::ptr_plausible(fw)) continue;
        for (size_t f = kScanStart; f + sizeof(void*) <= kFileWriterSpan; f += sizeof(void*)) {
            const char* s = nullptr;
            char path[1024];
            if (probe::read_field(fw, f, &s) && probe::read_path(s, path, sizeof(path), false) &&
                access(path, F_OK) == 0) {
                g_output_file_writer = fw;
                HP_INFO("%s: dumping to %s", kAgent, path);
                return;
            }
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Session lifecycle
// ─────────────────────────────────────────────────────────────────────────────

static void refuse_dump(const char* reason) {
    g_refusal_reason = reason;
    g_blocked_requests.fetch_add(1, std::memory_order_relaxed);
    HP_ERR("%s: refusing heap dump because %s", kAgent, reason);
}

static bool force_flush_patch_failure() { // test hook for the fail-closed paths
    const char* env = getenv("HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH");
    return env && env[0] != '\0' && strcmp(env, "0") != 0;
}

static void replacement_flush(void* self);

static bool install_flush_patch() {
    if (g_orig_flush) return true;
    if (force_flush_patch_failure()) {
        HP_INFO("%s: forcing DumpWriter::flush patch failure for test", kAgent);
        return false;
    }
    if (!g_flush_patch._init(HP_SLOT(DumpWriter, flush), replacement_flush)) {
        HP_ERR("%s: VtablePatch on DumpWriter::flush failed", kAgent);
        return false;
    }
    g_orig_flush = g_flush_patch.orig;
    return true;
}

static void revert_flush_patch() {
    g_flush_sanitizer_active.store(false, std::memory_order_release);
    if (!g_orig_flush) return;
    g_flush_patch.revert();
    g_orig_flush = nullptr;
}

static void release_claim() {
    g_session_claimed.store(false, std::memory_order_release);
}

// Claim the single session slot, reset per-session state and arm the flush
// hook.  Returns false (the dump must not run) when another dump is in
// progress or the flush hook cannot be installed.
static bool begin_session(bool deferred) {
    bool expected = false;
    if (!g_session_claimed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        refuse_dump("another heap dump session is already active; retry when it has finished");
        return false;
    }
    pthread_mutex_lock(&g_mutex);
    g_writer_count = 0;
    g_overflow_logged = false;
    g_blind_logged = false;
    g_known_layout = WriterLayout{};
    g_session_poisoned = false;
    g_poison_logged = false;
    g_session_deferred = deferred;
    g_session_finished = false;
    g_output_file_writer = nullptr;
    pthread_mutex_unlock(&g_mutex);
    g_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_degraded_flushes.store(0, std::memory_order_relaxed);

    if (!install_flush_patch()) {
        refuse_dump("DumpWriter::flush could not be sanitized (the flush hook did not install)");
        release_claim();
        return false;
    }
    g_flush_sanitizer_active.store(true, std::memory_order_release);
    return true;
}

// Finish the current session exactly once: disarm the flush hook and publish
// the counters.  Does not release the claim.
static void finish_session(bool saw_end_record) {
    pthread_mutex_lock(&g_mutex);
    const bool already = g_session_finished;
    g_session_finished = true;
    const size_t writers = g_writer_count;
    pthread_mutex_unlock(&g_mutex);
    if (already) return;

    revert_flush_patch();
    const uint64_t arrays = g_zeroed_arrays.load(std::memory_order_relaxed);
    const uint64_t bytes = g_zeroed_bytes.load(std::memory_order_relaxed);
    g_total_zeroed_arrays.fetch_add(arrays, std::memory_order_relaxed);
    g_total_zeroed_bytes.fetch_add(bytes, std::memory_order_relaxed);
    HP_INFO("%s: zeroed %llu prim arrays, %llu bytes", kAgent, (unsigned long long)arrays,
            (unsigned long long)bytes);
    HP_INFO("%s: session complete, writers=%zu degradedFlushes=%llu%s", kAgent, writers,
            (unsigned long long)g_degraded_flushes.load(std::memory_order_relaxed),
            saw_end_record ? "" : " (no HEAP_DUMP_END seen)");
}

// ─────────────────────────────────────────────────────────────────────────────
// DumpWriter::flush replacement — the hot path
// ─────────────────────────────────────────────────────────────────────────────

class InStreamSink final : public hprof::PaSink {
  public:
    // DumpMerger re-flows already sanitized bytes through the main writer, so
    // spans can be visited twice; count only bytes actually changed.
    void on_pa_begin(hprof::HprofState& s) override { s.pa_counted = 0; }
    void on_pa_chunk(hprof::HprofState& s, uint8_t* at, size_t n) override {
        static const uint8_t kZeroBlk[65536] = {};
        for (size_t i = 0; i < n;) {
            size_t m = std::min(sizeof(kZeroBlk), n - i);
            if (memcmp(at + i, kZeroBlk, m) != 0) {
                memset(at + i, 0, m);
                if (!s.pa_counted) {
                    s.pa_counted = 1;
                    g_zeroed_arrays.fetch_add(1, std::memory_order_relaxed);
                }
                g_zeroed_bytes.fetch_add(m, std::memory_order_relaxed);
            }
            i += m;
        }
    }
};
static InStreamSink g_in_stream_sink;

// The final flush of the main writer is exactly the 9-byte HEAP_DUMP_END
// record (DumpMerger::merge_done writes it into an empty buffer).
static const uint8_t kEndRecord[9] = {hprof::TAG_HEAP_DUMP_END, 0, 0, 0, 0, 0, 0, 0, 0};

// 0xDE "HPROF-REDACT" record understood by hprof-analyzer >= 0.3.0 (and
// written by hprof-redact): tag, time 0, length 14, "HPROF-REDACT", mode 0x01
// (= primitive arrays only), reserved 0.  Other tools skip it by its length.
static const uint8_t kMarkerRecord[] = {
    0xDE,                                                           // tag
    0x00, 0x00, 0x00, 0x00,                                         // time
    0x00, 0x00, 0x00, 0x0E,                                         // length = 14
    'H',  'P',  'R',  'O',  'F', '-', 'R', 'E', 'D', 'A', 'C', 'T', // "HPROF-REDACT"
    0x01,                                                           // mode: arrays only
    0x00                                                            // reserved
};

struct FlushResult {
    Writer* writer = nullptr; // set when _pos still needs its post-flush confirmation
    bool end_of_dump = false;
};

// Sanitize the buffer `self` is about to flush.  Caller holds g_mutex.
static FlushResult sanitize_flush_locked(void* self) {
    FlushResult res;
    Writer* w = find_writer(self);
    if (!w) {
        WriterLayout layout;
        const Discovery d = discover_layout(self, &layout);
        if (d == Discovery::EMPTY_FLUSH) return res;
        w = add_writer(self);
        if (!w) {
            if (!g_overflow_logged) {
                g_overflow_logged = true;
                HP_ERR("%s: more than %zu DumpWriters in one dump; zeroing the extra ones", kAgent,
                       kMaxWriters);
            }
            blind_flush(self, layout);
            return res;
        }
        w->layout = layout;
        w->blinded = d == Discovery::INCONCLUSIVE;
        if (d == Discovery::OK && g_known_layout.off_buffer < 0) g_known_layout = layout;
        HP_DBG("%s: DumpWriter %p: _buffer=+0x%x _pos=+0x%x cap=%zu%s", kAgent, self,
               layout.off_buffer, layout.off_pos, layout.cap, w->blinded ? " (blinded)" : "");
    }
    if (w->blinded) {
        blind_flush(self, w->layout);
        return res;
    }

    uint8_t* buf = nullptr;
    size_t len = 0;
    if (!probe::read_field(self, (size_t)w->layout.off_buffer, &buf) ||
        !probe::read_field(self, (size_t)w->layout.off_pos, &len) || len > w->layout.cap) {
        w->blinded = true;
        blind_flush(self, w->layout);
        return res;
    }
    if (buf == nullptr || len == 0) return res; // nothing to write

    hprof::HprofState& s = w->hs;
    if (!w->pos_confirmed) {
        // First data of this writer: the main writer starts with the file
        // header, parallel dump workers directly with a heap-dump segment.
        if (buf[0] == 'J') {
            s.is_main = 1;
            remember_output_file_writer(self);
        } else {
            s.state = hprof::PS::TOP_TAG;
        }
        res.writer = w;
    }

    // gz dumps: DumpMerger copies each worker's gzip members through the main
    // writer with compression off.  Those bytes are not HPROF; a flush never
    // starts mid-record, so 1f 8b at a flush start marks the switch.
    if (s.is_main && len >= 2 && buf[0] == 0x1f && buf[1] == 0x8b) s.gz_merging = 1;
    if (!s.gz_merging) hprof::scan(s, buf, buf + len, g_in_stream_sink);

    if (s.is_main && len == sizeof(kEndRecord) && memcmp(buf, kEndRecord, len) == 0) {
        res.end_of_dump = true;
        // The marker goes in front of HEAP_DUMP_END: readers stop at the end.
        if (!g_config.skip_marker && w->layout.cap >= sizeof(kMarkerRecord) + len) {
            memmove(buf + sizeof(kMarkerRecord), buf, len);
            memcpy(buf, kMarkerRecord, sizeof(kMarkerRecord));
            *(size_t*)((char*)self + w->layout.off_pos) = sizeof(kMarkerRecord) + len;
            HP_INFO("%s: injected 0xDE redact marker before HEAP_DUMP_END", kAgent);
        }
    } else if (s.is_main && s.end_seen) {
        res.end_of_dump = true;
    }
    return res;
}

static void replacement_flush(void* self) {
    if (!g_flush_sanitizer_active.load(std::memory_order_acquire)) {
        g_orig_flush(self);
        return;
    }
    pthread_mutex_lock(&g_mutex);
    const FlushResult r = sanitize_flush_locked(self);
    pthread_mutex_unlock(&g_mutex);

    g_orig_flush(self);

    if (r.writer) {
        // The original flush resets _pos to 0; if our _pos field did not
        // change, the layout guess was wrong — stop trusting this writer.
        size_t after = 1;
        probe::read_field(self, (size_t)r.writer->layout.off_pos, &after);
        pthread_mutex_lock(&g_mutex);
        if (after == 0) {
            r.writer->pos_confirmed = true;
        } else {
            r.writer->blinded = true;
            HP_ERR("%s: DumpWriter %p: _pos candidate +0x%x was not reset by flush — "
                   "zeroing this writer from now on",
                   kAgent, self, r.writer->layout.off_pos);
        }
        pthread_mutex_unlock(&g_mutex);
    }

    if (r.end_of_dump) {
        finish_session(true);
        pthread_mutex_lock(&g_mutex);
        const bool deferred = g_session_deferred;
        pthread_mutex_unlock(&g_mutex);
        if (deferred) release_claim();
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Dump entry points
// ─────────────────────────────────────────────────────────────────────────────

using doit_fn_t = void (*)(void*);
static doit_fn_t g_orig_doit = nullptr;
using execute_fn_t = void (*)(void*, int, void*);
static execute_fn_t g_orig_execute = nullptr;
using dumpheap0_fn_t = void (*)(JNIEnv*, jobject, jstring, jboolean);
static dumpheap0_fn_t g_orig_dumpheap0 = nullptr;

// Run a request-level dump (jcmd / MXBean) inside a session; false = refused.
template <typename Invoke> static bool run_wrapped_session(Invoke&& invoke) {
    if (!begin_session(false)) return false;
    g_session_wrapped.store(true, std::memory_order_release);
    invoke();
    g_session_wrapped.store(false, std::memory_order_release);
    finish_session(false); // no-op when HEAP_DUMP_END already finished it
    release_claim();
    return true;
}

// HeapDumpDCmd::execute(DCmdSource, JavaThread*) — jcmd GC.heap_dump.
// On refusal jcmd prints nothing and no file is created; the reason is
// logged on the target JVM's stderr.
static void replacement_execute(void* self, int source, void* thread) {
    run_wrapped_session([&] { g_orig_execute(self, source, thread); });
}

// JMM DumpHeap0 — HotSpotDiagnosticMXBean.dumpHeap().  A refusal surfaces as
// an IOException to the caller, before the output file is created.
static void replacement_dumpheap0(JNIEnv* env, jobject self, jstring file, jboolean live) {
    if (run_wrapped_session([&] { g_orig_dumpheap0(env, self, file, live); })) return;
    char msg[256];
    snprintf(msg, sizeof(msg), "%s refused heap dump because %s", kAgent, g_refusal_reason);
    if (jclass io = env->FindClass("java/io/IOException")) env->ThrowNew(io, msg);
}

// VM_HeapDumper::doit — every dump passes through here.  Inside a wrapped
// session it just runs; otherwise (jmap, -XX:+HeapDumpOnOutOfMemoryError,
// HeapDumpBeforeFullGC, …) it opens a deferred session.
static void replacement_doit(void* vm_op) {
    if (g_session_wrapped.load(std::memory_order_acquire)) {
        g_orig_doit(vm_op);
        return;
    }
    if (!begin_session(true)) return; // refused: the dump writes nothing
    g_orig_doit(vm_op);
    pthread_mutex_lock(&g_mutex);
    const bool nothing_written = g_writer_count == 0 && !g_session_finished;
    pthread_mutex_unlock(&g_mutex);
    if (nothing_written) { // nothing will ever flush: finish now
        finish_session(false);
        release_claim();
    }
}

// ~FileWriter — reached on every dump path, including dumps that fail
// mid-write (ENOSPC, I/O error) where DumpMerger skips HEAP_DUMP_END and the
// flush hook would never finish a deferred session.  Only the FileWriter of
// the dump's output file counts (parallel workers write segment files).
// Runs before the original destructor: the deleting variant frees `fw`.
using fw_dtor_fn_t = void (*)(void*);
static fw_dtor_fn_t g_orig_fw_dtor_deleting = nullptr;
static fw_dtor_fn_t g_orig_fw_dtor_complete = nullptr;

// Path of a FileWriter (char* _path among its first fields), if it names an
// existing file.
static bool file_writer_path(const void* fw, char* path, size_t cap) {
    static constexpr size_t kFileWriterSpan = 5 * sizeof(void*);
    for (size_t f = kScanStart; f + sizeof(void*) <= kFileWriterSpan; f += sizeof(void*)) {
        const char* str = nullptr;
        if (probe::read_field(fw, f, &str) && probe::read_path(str, path, cap, false) &&
            access(path, F_OK) == 0)
            return true;
    }
    return false;
}

static void finish_session_on_fw_dtor(void* fw) {
    if (!g_session_claimed.load(std::memory_order_acquire)) return;
    pthread_mutex_lock(&g_mutex);
    const bool poisoned = g_session_poisoned;
    pthread_mutex_unlock(&g_mutex);
    if (poisoned) { // unzeroable bytes were written: leave no usable dump behind
        char path[1024];
        if (file_writer_path(fw, path, sizeof(path)) && truncate(path, 0) == 0)
            HP_ERR("%s: truncated %s (a DumpWriter could not be sanitized)", kAgent, path);
    }
    pthread_mutex_lock(&g_mutex);
    const bool ours = fw == g_output_file_writer && !g_session_finished;
    const bool deferred = g_session_deferred;
    pthread_mutex_unlock(&g_mutex);
    if (!ours) return;
    HP_INFO("%s: dump output closed before HEAP_DUMP_END (failed dump?) — finishing session",
            kAgent);
    finish_session(false);
    if (deferred) release_claim();
}

static void replacement_fw_dtor_deleting(void* fw) {
    finish_session_on_fw_dtor(fw);
    if (g_orig_fw_dtor_deleting) g_orig_fw_dtor_deleting(fw);
}
static void replacement_fw_dtor_complete(void* fw) {
    finish_session_on_fw_dtor(fw);
    if (g_orig_fw_dtor_complete) g_orig_fw_dtor_complete(fw);
}

// ── JMM DumpHeap0 slot (libmanagement_ext) ───────────────────────────────────
// jmm_interface_management_ext points at a JmmInterface function table
// (jmm.h).  DumpHeap0 is entry 30 of that table on JDK 21–26; the table is a
// versioned C interface, not a HotSpot-internal struct.
static constexpr size_t kJmmDumpHeap0Index = 30;
static void** g_jmm_dumpheap0_slot = nullptr;
static std::atomic<bool> g_mx_patch_installed{false};

static bool write_readonly_slot(void** slot, void* value) {
    if (!hp::make_writable(slot, sizeof(void*))) return false;
    *slot = value;
#ifdef __APPLE__
    hp::restore_protection(slot, sizeof(void*), VM_PROT_READ);
#else
    hp::restore_protection(slot, sizeof(void*), PROT_READ);
#endif
    return true;
}

static void try_install_mx_dumpheap_patch() {
    if (g_mx_patch_installed.load(std::memory_order_acquire)) return;
    void** iface = (void**)hp::find_symbol("libmanagement_ext", jmm_management_ext_interface, true);
    if (!iface || !*iface) return;
    void** slot = (void**)*iface + kJmmDumpHeap0Index;
    void* orig = *slot;
    if (!write_readonly_slot(slot, (void*)replacement_dumpheap0)) return;
    g_orig_dumpheap0 = (dumpheap0_fn_t)orig;
    g_jmm_dumpheap0_slot = slot;
    g_mx_patch_installed.store(true, std::memory_order_release);
    HP_INFO("%s: patched JMM DumpHeap0 slot via management extension table", kAgent);
}

static void revert_mx_dumpheap_patch() {
    if (!g_mx_patch_installed.exchange(false, std::memory_order_acq_rel)) return;
    write_readonly_slot(g_jmm_dumpheap0_slot, (void*)g_orig_dumpheap0);
    g_jmm_dumpheap0_slot = nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
// JNI counters for Demo.java
// ─────────────────────────────────────────────────────────────────────────────

static jlong JNICALL n_zeroed_arrays(JNIEnv*, jclass) {
    return (jlong)g_total_zeroed_arrays.load(std::memory_order_relaxed);
}
static jlong JNICALL n_zeroed_bytes(JNIEnv*, jclass) {
    return (jlong)g_total_zeroed_bytes.load(std::memory_order_relaxed);
}
static jlong JNICALL n_blocked_requests(JNIEnv*, jclass) {
    return (jlong)g_blocked_requests.load(std::memory_order_relaxed);
}
static jlong JNICALL n_writers_seen(JNIEnv*, jclass) {
    pthread_mutex_lock(&g_mutex);
    jlong v = (jlong)g_writer_count;
    pthread_mutex_unlock(&g_mutex);
    return v;
}
static jlong JNICALL n_degraded_flushes(JNIEnv*, jclass) {
    return (jlong)g_degraded_flushes.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("zeroedArrays"), const_cast<char*>("()J"), (void*)n_zeroed_arrays},
    {const_cast<char*>("zeroedBytes"), const_cast<char*>("()J"), (void*)n_zeroed_bytes},
    {const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests},
    {const_cast<char*>("writersSeen"), const_cast<char*>("()J"), (void*)n_writers_seen},
    {const_cast<char*>("degradedFlushes"), const_cast<char*>("()J"), (void*)n_degraded_flushes},
};
static hp::NativeRegistrar g_natives("LDemo;", kNatives,
                                     (int)(sizeof(kNatives) / sizeof(kNatives[0])));

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI lifecycle
// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);
    // libmanagement_ext (and its JMM table) is loaded with HotSpotDiagnostic.
    char* sig = nullptr;
    if (jvmti->GetClassSignature(klass, &sig, nullptr) == JVMTI_ERROR_NONE && sig != nullptr) {
        if (strcmp(sig, "Lcom/sun/management/internal/HotSpotDiagnostic;") == 0 ||
            strcmp(sig, "Lsun/management/HotSpotDiagnostic;") == 0)
            try_install_mx_dumpheap_patch();
        jvmti->Deallocate((unsigned char*)sig);
    }
}

static void cleanup_agent(const char* reason) {
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;
    revert_flush_patch();
    revert_mx_dumpheap_patch();
    g_ctx.shutdown();
    HP_INFO("%s: reverted on %s", kAgent, reason);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup_agent("VMDeath");
}

static jint start_agent(JavaVM* vm, char* options, bool attached) {
    hp::g_log_level = hp::parse_log_level(options);
    if (!parse_options(options)) return JNI_ERR;
    const char* force = getenv("HEAP_DUMPER_SANITIZER_TEST_FORCE_UNKNOWN_LAYOUT");
    g_force_unknown_layout = force && (force[0] == '1' || force[0] == '2') ? force[0] - '0' : 0;
    g_cleanup_done.store(false, std::memory_order_relaxed);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& exec = g_ctx.patch_vtable(HEAPDUMP_DCMD_EXECUTE, (execute_fn_t)replacement_execute);
    auto& doit = g_ctx.patch_vtable(VM_HEAP_DUMPER_DOIT, (doit_fn_t)replacement_doit);
    auto& fw_d0 = g_ctx.patch_vtable("libjvm", FILEWRITER_VTABLE, FILEWRITER_DTOR_DELETING,
                                     (fw_dtor_fn_t)replacement_fw_dtor_deleting);
    auto& fw_d1 = g_ctx.patch_vtable("libjvm", FILEWRITER_VTABLE, FILEWRITER_DTOR_COMPLETE,
                                     (fw_dtor_fn_t)replacement_fw_dtor_complete);
    g_orig_execute = exec.orig;
    g_orig_doit = doit.orig;
    g_orig_fw_dtor_deleting = fw_d0.orig;
    g_orig_fw_dtor_complete = fw_d1.orig;
    if (!g_ctx.ok()) {
        // Without VMDeath registered nothing would ever revert the patches
        // that did apply (and they would call null originals): roll back.
        HP_ERR("%s: patch failed (%.*s) — rolling back; heap dumps are NOT sanitized", kAgent,
               (int)g_ctx.error_message().size(), g_ctx.error_message().data());
        g_ctx.shutdown();
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    if (!hp::setup_events(g_jvmti, kAgent, cbs, {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;

    if (attached) try_install_mx_dumpheap_patch(); // HotSpotDiagnostic may be loaded already
    HP_INFO("%s: patched VM_HeapDumper::doit — HPROF prim-array stream sanitizer active%s", kAgent,
            attached ? " (attached)" : "");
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
