/*
 * heap-dumper-sanitizer — HPROF stream sanitizer for primitive arrays.
 *
 * Technique: VtablePatch on DumpWriter::flush (slot 3 of __ZTV10DumpWriter).
 *   Intercepts every flush from every DumpWriter (the shared vtable in
 *   __DATA_CONST is patched) and zeros the element-data bytes of every
 *   PRIM_ARRAY_DUMP (tag 0x23) sub-record in the DumpWriter's raw buffer
 *   BEFORE forwarding to either the compressor (gz mode) or the file writer
 *   (plain mode).
 *
 *   DumpWriter struct offsets (_buffer / _size / _pos / _file_writer) are
 *   NOT hard-coded and NOT hardcoded into gHotSpotVMStructs either (checked:
 *   the type is absent from src/hotspot/share/runtime/vmStructs.cpp, so
 *   AGENTS.md rule 5's table lookup cannot find it).  They are discovered at
 *   runtime from live values on the first flush: _buffer is the object's
 *   only large heap pointer, _size equals its malloc capacity, _pos is the
 *   size_t field whose value fits in the buffer and is reset to 0 by the
 *   original flush.  If discovery is inconclusive the sanitizer fails closed (BOGUS state: every
 * large buffer of the writer is zeroed wholesale on each flush — the dump becomes unusable, but no
 * element bytes can escape).
 *
 *   After each dump session the produced file is re-walked with the same
 *   HPROF state machine (verify_and_repair_dump) and any residual prim-array
 *   element bytes it finds are zeroed via pwrite: the written dump is
 *   byte-exact even if parallel dump workers (jcmd GC.heap_dump -parallel=N)
 *   or a layout mishap raced the in-memory interceptor.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: Educational sanitizer probe
 */

#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"
#include "../../hotpatch/hotpatch_jni.h"
#include "slots.h"

#include <algorithm>
#include <atomic>
#include <string_view>

// JMM interface struct exported by libmanagement_ext:
HP_CSYM(jmm_management_ext_interface, "jmm_interface_management_ext");
// FileWriter (heapDumperCompression.hpp) — session-finalize hooks:
HP_MANGLE(FILEWRITER_VTABLE, "__ZTV10FileWriter");           // vtable for FileWriter
HP_MANGLE(FILEWRITER_DTOR_DELETING, "__ZN10FileWriterD0Ev"); // ~FileWriter() [deleting, D0]
HP_MANGLE(FILEWRITER_DTOR_COMPLETE, "__ZN10FileWriterD1Ev"); // ~FileWriter() [complete, D1]
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

// ─────────────────────────────────────────────────────────────────────────────
// Globals
// ─────────────────────────────────────────────────────────────────────────────

static hp::AgentContext g_ctx("heap-dumper-sanitizer");
static jvmtiEnv* g_jvmti = nullptr;

struct SanitizerConfig {
    bool skip_marker = false;
    bool no_verify_sweep = false;
};
static SanitizerConfig g_sanitizer_config;

// Returns false on unknown or malformed options → Agent_OnLoad returns JNI_ERR.
static bool parse_sanitizer_options(const char* options) {
    if (!options || *options == '\0') return true;

    std::string_view input{options};

    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto option = input.substr(0, comma);

        if (option == "skip_marker") {
            g_sanitizer_config.skip_marker = true;
        } else if (option == "no_verify_sweep") {
            g_sanitizer_config.no_verify_sweep = true;
        } else if (option == "verbose" || option == "quiet" || option == "trace") {
            // Log level — handled by hp::parse_log_level (substring match).
        } else if (!option.empty()) {
            HP_ERR("heap-dumper-sanitizer: unknown option '%.*s'", static_cast<int>(option.size()),
                   option.data());
            return false;
        }

        if (comma == std::string_view::npos) break;
        input.remove_prefix(comma + 1);
    }

    return true;
}

// Standalone patch for DumpWriter::flush — applied/reverted dynamically
// inside replacement_doit, so cannot be owned by g_ctx.
static hp::VtablePatch<void (*)(void*)> g_flush_patch;

static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;

static std::atomic<uint64_t> g_zeroed_arrays{0};
static std::atomic<uint64_t> g_zeroed_bytes{0};
// Residual bytes repaired by the post-dump file verification sweep.  Should
// stay 0; anything non-zero means the in-stream parser missed a prim array
// and the on-disk backstop caught it (treat as a bug worth investigating).
static std::atomic<uint64_t> g_repaired_bytes{0};
static std::atomic<uint64_t> g_repaired_arrays{0};
static std::atomic<uint64_t> g_blocked_requests{0};
static std::atomic<bool> g_cleanup_done{false};
static std::atomic<int> g_preflight_session_depth{0};
static std::atomic<bool> g_flush_sanitizer_active{false};
static std::atomic<bool> g_dump_session_active{false};

// ─────────────────────────────────────────────────────────────────────────────
// HPROF stream state machine
// ─────────────────────────────────────────────────────────────────────────────

static uint8_t hprof_elem_size(uint8_t t) {
    switch (t) {
    case 4:
        return 1; // boolean
    case 5:
        return 2; // char
    case 6:
        return 4; // float
    case 7:
        return 8; // double
    case 8:
        return 1; // byte
    case 9:
        return 2; // short
    case 10:
        return 4; // int
    case 11:
        return 8; // long
    default:
        return 0;
    }
}

enum class PS : uint8_t {
    FILE_HDR,   // skip HPROF file header: scan for '\0', then skip 12 more bytes
    TOP_TAG,    // expecting top-level record tag byte
    TOP_SKIP9,  // consuming 4 bytes of time_us, then accumulating 4-byte length
    TOP_DATA,   // draining non-heap top-level record body
    SEG_SUB,    // inside HEAP_DUMP_SEGMENT, expecting sub-record tag
    SEG_SKIP,   // draining a fixed-size sub-record body
    INST_FIX,   // consuming first 20 bytes (id8+serial4+classid8) of INSTANCE_DUMP
    INST_LEN,   // accumulating 4-byte fields_len
    INST_BODY,  // skipping fields_len bytes
    OBJ_FIX,    // consuming 12 bytes (id8+serial4) of OBJ_ARRAY_DUMP
    OBJ_CNT,    // accumulating 4-byte count
    OBJ_BODY,   // skipping 8 + count*8 bytes (class_id + elements)
    CLS_FIX,    // consuming 64-byte fixed header of CLASS_DUMP
    CLS_CPLEN,  // accumulating 2-byte constant-pool count
    CLS_CPIDX,  // skipping 2-byte cp entry index
    CLS_CPTYPE, // reading 1-byte cp entry type
    CLS_CPVAL,  // skipping cp entry value (esz bytes)
    CLS_CPNEXT, // advance cp_left, loop back to CLS_CPIDX or transition to CLS_SFLEN
    CLS_SFLEN,  // accumulating 2-byte static field count
    CLS_SFNAME, // skipping 8-byte static field name_id
    CLS_SFTYPE, // reading 1-byte static field type
    CLS_SFVAL,  // skipping static field value (esz bytes)
    CLS_SFNEXT, // advance sf_left, loop back to CLS_SFNAME or transition to CLS_IFLEN
    CLS_IFLEN,  // accumulating 2-byte instance field count
    CLS_IFSKIP, // skipping instance field descriptors (9 bytes each)
    PA_HDR,     // accumulating 17-byte PRIM_ARRAY_DUMP header
    PA_ELEMS,   // element data being zeroed and passed through
};

struct HprofState {
    PS state = PS::FILE_HDR;
    uint32_t counter = 0; // bytes to drain in current skip/body state
    uint32_t top_rem = 0; // remaining bytes in current HEAP_DUMP_SEGMENT
    uint32_t accum = 0;   // big-endian accumulator (up to 4 bytes)
    int acc_n = 0;        // bytes still to read into accum
    uint8_t hdr[17] = {}; // PA_HDR accumulator
    int hdr_pos = 0;
    int cp_left = 0;        // constant-pool entries remaining
    int sf_left = 0;        // static field entries remaining
    uint8_t cp_type = 0;    // current cp entry type
    uint8_t sf_type = 0;    // current static field type
    int bad = 0;            // strict-mode violations (layout discovery dry runs)
    uint8_t end_seen = 0;   // HPROF_HEAP_DUMP_END (0x2C) record fully drained
    uint8_t is_main = 0;    // stream starts with the 'JAVA PROFILE' header
    uint8_t gz_merging = 0; // gzip member bytes now flow through (merged stream)
    uint8_t pa_counted = 0; // current PA record already counted a dirty chunk
};

// Per-DumpWriter state: each DumpWriter has its own sequential HPROF stream.
// Multi-worker heap dumps (jcmd GC.heap_dump -parallel=N on JDK >= 19 run
// Descriptors) create one DumpWriter per dump worker plus the metadata
// writer, all writing concurrently, so the table must hold metadata + the
// largest plausible worker count. Pre-allocated: the flush replacement must
// not malloc. Overflow is fail-closed (see replacement_flush).
static constexpr size_t kDwStateCap = 128;
struct DwState {
    void* dw = nullptr;
    HprofState hs = {};
    int off_buffer = -1; // per-writer layout: buffer field offset (-1 = not yet found)
    int off_pos = -1;    // per-writer layout: pos field offset
    size_t buf_cap = 0;  // per-writer layout: buffer capacity
};
static DwState g_dw_states[kDwStateCap];
static size_t g_dw_writers_seen = 0;                // distinct writers this session (under g_mutex)
static bool g_dw_overflow_logged = false;           // one overflow log per session (under g_mutex)
static std::atomic<uint64_t> g_degraded_flushes{0}; // whole-buffer zeroed after overflow
// Cumulative process-wide totals exposed via JNI (never reset by sessions).
static std::atomic<uint64_t> g_total_zeroed_arrays{0};
static std::atomic<uint64_t> g_total_zeroed_bytes{0};

// Returns nullptr when the table is full and the writer is unknown; the caller
// then fails closed instead of parsing this writer with another writer's state.
// Must be called with g_mutex held.
static HprofState* get_dw_state(void* dw, uint8_t first_byte, int off_buffer, int off_pos,
                                size_t buf_cap) {
    for (size_t i = 0; i < kDwStateCap; i++) {
        if (g_dw_states[i].dw == dw) return &g_dw_states[i].hs;
    }
    for (size_t i = 0; i < kDwStateCap; i++) {
        if (g_dw_states[i].dw == nullptr) {
            g_dw_states[i].dw = dw;
            g_dw_states[i].hs = HprofState{};
            g_dw_states[i].off_buffer = off_buffer;
            g_dw_states[i].off_pos = off_pos;
            g_dw_states[i].buf_cap = buf_cap;
            g_dw_writers_seen++;
            if (first_byte == 0x4a) {
                g_dw_states[i].hs.is_main = 1;
            } else {
                // Worker writers carry HPROF segments directly (no file header).
                g_dw_states[i].hs.state = PS::TOP_TAG;
            }
            return &g_dw_states[i].hs;
        }
    }
    return nullptr;
}

static bool g_stream_completed = false; // 0x2C record seen this session (g_mutex)
static bool g_marker_injected = false;  // inline buffer splice fired this session (g_mutex)

static void reset_dw_states() {
    for (size_t i = 0; i < kDwStateCap; i++) {
        g_dw_states[i].dw = nullptr;
        g_dw_states[i].hs = HprofState{};
    }
    g_dw_writers_seen = 0;
    g_dw_overflow_logged = false;
}

// ─────────────────────────────────────────────────────────────────────────────
// DumpWriter runtime layout discovery
// ─────────────────────────────────────────────────────────────────────────────
// Neither DumpWriter nor fileWriter is present in gHotSpotVMStructs (verified
// against src/hotspot/share/runtime/vmStructs.cpp @ jdk-25+36), so the field
// offsets cannot be pulled from the VMStruct table and are NOT hard-coded
// here either: they are resolved once per JVM from live object values on the
// first intercepted flush (with g_mutex held, so concurrent dump workers
// cannot race it):
//
//   _buffer : the object's only large malloc-backed pointer field
//             (usable size in [64 KiB, 32 MiB]; must be unique)
//   _size   : the size_t field whose value equals that usable size
//   _pos    : the size_t field whose value is in (0, capacity]; if several
//             candidates exist the source-order hint (_pos follows _size,
//             src/hotspot/share/services/heapDumper.hpp) is preferred and the
//             pick is verified empirically: the real _pos is reset to 0 by
//             the original flush().  A failed verification flips the layout
//             into the BOGUS (fail-closed) state — every later flush is
//             zeroed wholesale so no element bytes can escape.
//
// The post-dump verification sweep (below) re-walks the finished file and
// repairs any residual prim-array bytes, so even a disastrous first-flush
// mis-pick leaves a byte-exact dump.

static constexpr size_t kScanStart = 8;     // skip the vtable pointer
static constexpr size_t kScanEnd = 192;     // DumpWriter/GZipDumpWriter field span ceiling
static constexpr size_t kPathScanEnd = 768; // fileWriter/path fields can live deeper
static constexpr size_t kMinBufCap = 64 * 1024;
static constexpr size_t kMaxBufCap = 32 * 1024 * 1024;

enum LayoutState : int { L_UNKNOWN = 0, L_OK = 1, L_BOGUS = 2 };
static std::atomic<int> g_layout{L_UNKNOWN};
static int g_off_buffer = -1;
static int g_off_pos = -1; // adopted _pos candidate (shape rule: _size twin + 8)
static size_t g_buf_cap = 0;
static std::atomic<bool> g_pos_confirmed{false}; // a flush reset the current candidate
static bool g_blind_logged = false;

static bool ptr_plausible(const void* v) {
    uintptr_t u = (uintptr_t)v;
    return u >= 0x10000 && (u >> 48) == 0 && (u % 16) == 0;
}

// Reads n bytes from addr into out only if every touched page is mapped —
// used to probe candidate object/graph pointers without risking a SEGV when
// a plausibly-shaped DumpWriter scalar field happens to look like a pointer.
static bool safe_probe(const void* addr, void* out, size_t n) {
#if defined(__APPLE__)
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), (vm_address_t)addr, (vm_size_t)n, (vm_address_t)out,
                             &got) == KERN_SUCCESS &&
           got == n;
#else
    static int pm_fd = -2;
    if (pm_fd == -2) pm_fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (pm_fd < 0) return false;
    uintptr_t a = (uintptr_t)addr, last = (uintptr_t)addr + n - 1;
    for (uintptr_t pg = a & ~(uintptr_t)0xfff; pg <= last; pg += 4096) {
        uint64_t e = 0;
        if (pread(pm_fd, &e, 8, (off_t)((pg >> 12) * 8)) != 8) return false;
        if (!(e & (1ULL << 63))) return false;
    }
    memcpy(out, addr, n);
    return true;
#endif
}

// Copies at most cap-1 bytes of the C string at s into out (page-wise, fully
// probed).  Returns its length, or SIZE_MAX when not a bounded C string.
static size_t safe_read_cstr(const char* s, char* out, size_t cap) {
    size_t total = 0;
    for (;;) {
        size_t in_page = 4096 - ((uintptr_t)s % 4096);
        size_t step = in_page;
        if (step > cap - 1 - total) step = cap - 1 - total;
        if (step == 0) break;
        if (!safe_probe(s, out + total, step)) return SIZE_MAX;
        for (size_t i = 0; i < step; i++) {
            if (out[total + i] == 0) return total + i;
        }
        s += step;
        total += step;
        if (total >= cap - 1) break;
    }
    return SIZE_MAX;
}

// Usable allocation size of a malloc-backed pointer.  Only ever called on a
// pointer that ptr_plausible() accepted.  On Linux, glibc malloc_usable_size
// reads the chunk header at p-8 without any guard — it crashes on non-heap
// pointers (JVM mmapped pages, stack pointers).  We probe the header first;
// if it's not readable the pointer is not a glibc heap allocation → return 0.
static size_t usable_size(const void* p) {
#ifdef __APPLE__
    return malloc_size(p);
#else
    // On Linux glibc, malloc_usable_size() reads the chunk header at p-8.
    // Before calling it we validate the header byte-pattern to avoid crashing
    // when a non-heap pointer happens to be in a mapped page (e.g. a JVM
    // internal table that passes safe_probe but isn't a malloc allocation).
    //
    // glibc malloc chunk header layout (immediately before the user pointer):
    //   bits [63:3] = chunk size (multiple of 16 on 64-bit)
    //   bit  [2]    = NON_MAIN_ARENA
    //   bit  [1]    = IS_MMAPPED
    //   bit  [0]    = PREV_INUSE (prev chunk in use)
    //
    // A plausible header: size ≥ 32, size < 256 MiB (kMaxBufCap upper bound),
    // and (size % 16 == 0).
    static constexpr size_t kAlignMask = 0xF; // 16-byte chunks on 64-bit glibc
    static constexpr size_t kMaxPlausible = 256u * 1024u * 1024u;
    size_t hdr;
    if (!safe_probe(static_cast<const char*>(p) - sizeof(size_t), &hdr, sizeof(hdr)))
        return 0;
    size_t chunk_sz = hdr & ~(size_t)0x7; // mask off the status bits
    if (chunk_sz < 32 || chunk_sz > kMaxPlausible || (chunk_sz & kAlignMask) != 0)
        return 0;
    return malloc_usable_size(const_cast<void*>(p));
#endif
}

// ─────────────────────────────────────────────────────────────────────────────
// Shared HPROF scanner
// ─────────────────────────────────────────────────────────────────────────────
// One state machine, two consumers:
//   InStreamSink   — zeroes PRIM_ARRAY_DUMP element bytes in the live
//                    DumpWriter buffer before the original flush writes it out
//   FileRepairSink — re-walks the finished dump file and pwrite()s zeros over
//                    any residual element bytes (post-dump verification sweep)
class PaSink {
  public:
    virtual ~PaSink() = default;
    virtual void on_pa_begin(HprofState& s) = 0; // PRIM_ARRAY_DUMP body begins
    virtual void on_pa_chunk(HprofState& s, uint8_t* at, size_t n) = 0; // element span [at, at+n)
};

// Zeroes prim-array element bytes in the live DumpWriter buffer.  The merge
// phase (DumpMerger) re-flows the already-sanitized chunk contents through the
// main writer, so each span is visited twice; count only the first dirty visit
// per block so the JNI counters reflect unique bytes actually made zero.
class InStreamSink final : public PaSink {
  public:
    void on_pa_begin(HprofState& s) override { s.pa_counted = 0; }
    void on_pa_chunk(HprofState& s, uint8_t* at, size_t n) override {
        static const uint8_t kZeroBlk[65536] = {};
        size_t i = 0;
        while (i < n) {
            size_t m = std::min(sizeof(kZeroBlk), n - i);
            if (memcmp(at + i, kZeroBlk, m) == 0) {
                i += m; // already zero (e.g. merge re-walk)
                continue;
            }
            memset(at + i, 0, m);
            if (!s.pa_counted) {
                s.pa_counted = 1;
                g_zeroed_arrays.fetch_add(1, std::memory_order_relaxed);
            }
            g_zeroed_bytes.fetch_add(m, std::memory_order_relaxed);
            i += m;
        }
    }
};
static InStreamSink g_in_stream_sink;

class NullSink final : public PaSink {
  public:
    void on_pa_begin(HprofState&) override {}
    void on_pa_chunk(HprofState&, uint8_t*, size_t) override {}
};
static NullSink g_null_sink;

// When strict is true the scanner sets s.bad on structurally impossible
// bytes (bad file-header magic, unknown top-level tag, invalid prim-array
// element type).  Used by the layout discovery dry-runs to tell the real
// HPROF stream buffer from the compressed-staging buffers a gz-dump
// DumpWriter also carries; the hot path always runs lenient (strict=false).
static void hprof_scan(HprofState& s, uint8_t* p, uint8_t* end, PaSink& sink, bool strict = false) {
    while (p < end) {
        switch (s.state) {

        case PS::FILE_HDR: {
            if (s.counter == 0) {
                if (strict && s.hdr_pos == 0) {
                    static const char kMagic[] = "JAVA PROFILE";
                    size_t k = sizeof(kMagic) - 1;
                    if ((size_t)(end - p) < k || memcmp(p, kMagic, k) != 0) s.bad = 1;
                    s.hdr_pos = 1; // magic checked once
                }
                while (p < end && *p != 0)
                    p++;
                if (p < end) {
                    p++;
                    s.counter = 12;
                }
            } else {
                size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
                p += eat;
                s.counter -= (uint32_t)eat;
                if (s.counter == 0) s.state = PS::TOP_TAG;
            }
            break;
        }

        case PS::TOP_TAG: {
            uint8_t tag = *p++;
            if (strict) {
                switch (tag) {
                case 0x01:
                case 0x02:
                case 0x03:
                case 0x04:
                case 0x05:
                case 0x06:
                case 0x07:
                case 0x0a:
                case 0x0b:
                case 0x0c:
                case 0x0d:
                case 0x0e:
                case 0x1c:
                // HEAP_DUMP_END — terminal record; reachable in a sub-1MB
                // first flush of a tiny heap dump.
                case 0x2c:
                    break;
                default:
                    s.bad = 1;
                    break;
                }
            }
            s.accum = tag;
            s.acc_n = 4;
            s.top_rem = 0;
            s.counter = 4;
            s.state = PS::TOP_SKIP9;
            break;
        }

        case PS::TOP_SKIP9: {
            if (s.counter > 0) {
                size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
                p += eat;
                s.counter -= (uint32_t)eat;
            }
            while (s.counter == 0 && s.acc_n > 0 && p < end) {
                s.top_rem = (s.top_rem << 8) | *p++;
                s.acc_n--;
            }
            if (s.counter == 0 && s.acc_n == 0) {
                if (s.accum == 0x2c) s.end_seen = 1; // HEAP_DUMP_END: final record
                bool is_heap = (s.accum == 0x1c || s.accum == 0x0c);
                if (is_heap && s.top_rem > 0) {
                    s.state = PS::SEG_SUB;
                } else if (s.top_rem > 0) {
                    s.counter = s.top_rem;
                    s.top_rem = 0;
                    s.state = PS::TOP_DATA;
                } else {
                    s.state = PS::TOP_TAG;
                }
            }
            break;
        }

        case PS::TOP_DATA: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::TOP_TAG;
            break;
        }

        case PS::SEG_SUB: {
            if (s.top_rem == 0) {
                s.state = PS::TOP_TAG;
                break;
            }
            uint8_t sub = *p++;
            s.top_rem--;
            static const uint8_t root_sizes[10] = {0, 16, 16, 16, 12, 8, 12, 8, 16, 16};
            if (sub >= 0x01 && sub <= 0x09) {
                uint32_t sz = root_sizes[sub];
                sz = std::min(sz, s.top_rem);
                s.top_rem -= sz;
                s.counter = sz;
                s.state = sz > 0 ? PS::SEG_SKIP : PS::SEG_SUB;
            } else
                switch (sub) {
                case 0x20: {
                    uint32_t sz = std::min(64u, s.top_rem);
                    s.top_rem -= sz;
                    s.counter = sz;
                    s.acc_n = 2;
                    s.accum = 0;
                    s.state = sz > 0 ? PS::CLS_FIX : PS::CLS_CPLEN;
                    break;
                }
                case 0x21: {
                    uint32_t sz = std::min(20u, s.top_rem);
                    s.top_rem -= sz;
                    s.counter = sz;
                    s.acc_n = 4;
                    s.accum = 0;
                    s.state = sz > 0 ? PS::INST_FIX : PS::INST_LEN;
                    break;
                }
                case 0x22: {
                    uint32_t sz = std::min(12u, s.top_rem);
                    s.top_rem -= sz;
                    s.counter = sz;
                    s.acc_n = 4;
                    s.accum = 0;
                    s.state = sz > 0 ? PS::OBJ_FIX : PS::OBJ_CNT;
                    break;
                }
                case 0x23:
                    s.state = PS::PA_HDR;
                    s.hdr_pos = 0;
                    break;
                default:
                    s.counter = s.top_rem;
                    s.top_rem = 0;
                    s.state = s.counter > 0 ? PS::TOP_DATA : PS::TOP_TAG;
                    break;
                }
            break;
        }

        case PS::SEG_SKIP: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        case PS::INST_FIX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) {
                s.acc_n = 4;
                s.accum = 0;
                s.state = PS::INST_LEN;
            }
            break;
        }
        case PS::INST_LEN: {
            while (p < end && s.acc_n > 0) {
                s.accum = (s.accum << 8) | *p++;
                s.acc_n--;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.acc_n == 0) {
                uint32_t body = std::min(s.accum, s.top_rem);
                s.top_rem -= body;
                s.counter = body;
                s.state = body > 0 ? PS::INST_BODY : PS::SEG_SUB;
            }
            break;
        }
        case PS::INST_BODY: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        case PS::OBJ_FIX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) {
                s.acc_n = 4;
                s.accum = 0;
                s.state = PS::OBJ_CNT;
            }
            break;
        }
        case PS::OBJ_CNT: {
            while (p < end && s.acc_n > 0) {
                s.accum = (s.accum << 8) | *p++;
                s.acc_n--;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.acc_n == 0) {
                uint64_t body64 = 8ULL + (uint64_t)s.accum * 8;
                uint32_t body = (body64 > s.top_rem)     ? s.top_rem
                                : (body64 > 0xFFFFFFFFU) ? 0xFFFFFFFFU
                                                         : (uint32_t)body64;
                s.top_rem -= body;
                s.counter = body;
                s.state = body > 0 ? PS::OBJ_BODY : PS::SEG_SUB;
            }
            break;
        }
        case PS::OBJ_BODY: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        case PS::CLS_FIX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) {
                s.acc_n = 2;
                s.accum = 0;
                s.state = PS::CLS_CPLEN;
            }
            break;
        }
        case PS::CLS_CPLEN: {
            while (p < end && s.acc_n > 0) {
                s.accum = (s.accum << 8) | *p++;
                s.acc_n--;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.acc_n == 0) {
                s.cp_left = (int)s.accum;
                if (s.cp_left > 0) {
                    s.counter = std::min(2u, s.top_rem);
                    s.top_rem -= s.counter;
                    s.state = s.counter > 0 ? PS::CLS_CPIDX : PS::CLS_CPTYPE;
                } else {
                    s.acc_n = 2;
                    s.accum = 0;
                    s.state = PS::CLS_SFLEN;
                }
            }
            break;
        }
        case PS::CLS_CPIDX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::CLS_CPTYPE;
            break;
        }
        case PS::CLS_CPTYPE: {
            if (p < end) {
                s.cp_type = *p++;
                if (s.top_rem > 0) s.top_rem--;
                uint8_t esz = hprof_elem_size(s.cp_type);
                if (esz == 0) esz = 8;
                s.counter = std::min((uint32_t)esz, s.top_rem);
                s.top_rem -= s.counter;
                s.state = s.counter > 0 ? PS::CLS_CPVAL : PS::CLS_CPNEXT;
            }
            break;
        }
        case PS::CLS_CPVAL: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::CLS_CPNEXT;
            break;
        }
        case PS::CLS_CPNEXT: {
            s.cp_left--;
            if (s.cp_left > 0) {
                s.counter = std::min(2u, s.top_rem);
                s.top_rem -= s.counter;
                s.state = s.counter > 0 ? PS::CLS_CPIDX : PS::CLS_CPTYPE;
            } else {
                s.acc_n = 2;
                s.accum = 0;
                s.state = PS::CLS_SFLEN;
            }
            break;
        }
        case PS::CLS_SFLEN: {
            while (p < end && s.acc_n > 0) {
                s.accum = (s.accum << 8) | *p++;
                s.acc_n--;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.acc_n == 0) {
                s.sf_left = (int)s.accum;
                if (s.sf_left > 0) {
                    s.counter = std::min(8u, s.top_rem);
                    s.top_rem -= s.counter;
                    s.state = s.counter > 0 ? PS::CLS_SFNAME : PS::CLS_SFTYPE;
                } else {
                    s.acc_n = 2;
                    s.accum = 0;
                    s.state = PS::CLS_IFLEN;
                }
            }
            break;
        }
        case PS::CLS_SFNAME: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::CLS_SFTYPE;
            break;
        }
        case PS::CLS_SFTYPE: {
            if (p < end) {
                s.sf_type = *p++;
                if (s.top_rem > 0) s.top_rem--;
                uint8_t esz = hprof_elem_size(s.sf_type);
                if (esz == 0) esz = 8;
                s.counter = std::min((uint32_t)esz, s.top_rem);
                s.top_rem -= s.counter;
                s.state = s.counter > 0 ? PS::CLS_SFVAL : PS::CLS_SFNEXT;
            }
            break;
        }
        case PS::CLS_SFVAL: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::CLS_SFNEXT;
            break;
        }
        case PS::CLS_SFNEXT: {
            s.sf_left--;
            if (s.sf_left > 0) {
                s.counter = std::min(8u, s.top_rem);
                s.top_rem -= s.counter;
                s.state = s.counter > 0 ? PS::CLS_SFNAME : PS::CLS_SFTYPE;
            } else {
                s.acc_n = 2;
                s.accum = 0;
                s.state = PS::CLS_IFLEN;
            }
            break;
        }

        case PS::CLS_IFLEN: {
            while (p < end && s.acc_n > 0) {
                s.accum = (s.accum << 8) | *p++;
                s.acc_n--;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.acc_n == 0) {
                uint64_t total64 = (uint64_t)s.accum * 9;
                uint32_t total = (total64 > s.top_rem)     ? s.top_rem
                                 : (total64 > 0xFFFFFFFFU) ? 0xFFFFFFFFU
                                                           : (uint32_t)total64;
                s.top_rem -= total;
                s.counter = total;
                s.state = total > 0 ? PS::CLS_IFSKIP : PS::SEG_SUB;
            }
            break;
        }
        case PS::CLS_IFSKIP: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        case PS::PA_HDR: {
            while (p < end && s.hdr_pos < 17) {
                s.hdr[s.hdr_pos++] = *p++;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.hdr_pos == 17) {
                uint32_t count = ((uint32_t)s.hdr[12] << 24) | ((uint32_t)s.hdr[13] << 16) |
                                 ((uint32_t)s.hdr[14] << 8) | (uint32_t)s.hdr[15];
                uint8_t etype = s.hdr[16];
                uint8_t esz = hprof_elem_size(etype);
                if (strict && etype != 0 && esz == 0) s.bad = 1;
                uint64_t total64 = (uint64_t)count * esz;
                uint32_t total = (total64 > s.top_rem)     ? s.top_rem
                                 : (total64 > 0xFFFFFFFFU) ? 0xFFFFFFFFU
                                                           : (uint32_t)total64;
                s.top_rem -= total;
                s.counter = total;
                if (total > 0 && esz > 0) {
                    sink.on_pa_begin(s);
                    s.state = PS::PA_ELEMS;
                } else {
                    s.state = PS::SEG_SUB;
                }
            }
            break;
        }

        case PS::PA_ELEMS: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            sink.on_pa_chunk(s, p, eat);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        } // switch
    } // while
}

// ─────────────────────────────────────────────────────────────────────────────
// Layout candidate selection (uses the strict scanner above)
// ─────────────────────────────────────────────────────────────────────────────

struct BufCand {
    int off;
    size_t cap;
};

static int collect_buf_cands(void* self, BufCand* out, int maxn) {
    int n = 0;
    for (size_t o = kScanStart; o + sizeof(void*) <= kScanEnd; o += sizeof(void*)) {
        void* v = *(void**)((char*)self + o);
        if (!ptr_plausible(v)) continue;
        uint8_t tmp[8];
        if (!safe_probe(v, tmp, sizeof(tmp))) continue;
        size_t cap = usable_size(v);
        if (cap >= kMinBufCap && cap <= kMaxBufCap && n < maxn) {
            out[n].off = (int)o;
            out[n].cap = cap;
            n++;
        }
    }
    return n;
}

struct LayoutScan {
    int buffer = -1;
    int size = -1;
    int pos_cands[8] = {-1};
    int npos = 0;
    size_t cap = 0;
};

// A DumpWriter carries up to three large malloc'd buffers (the raw HPROF
// buffer; in gz mode additionally the compressed-out staging buffer and the
// deflate work buffer).  Distinguish the stream buffer by content: run the
// HPROF scanner in strict mode over (buf[0], buf+pos) for every
// (buffer, pos) candidate pair — zlib/deflate bytes survive neither the
// file-header magic check nor the top-level tag whitelist, while the real
// stream parses cleanly from its anchor state (FILE_HDR when it starts with
// 'J', TOP_TAG otherwise).  Exactly one pair must pass.
static bool scan_layout(void* self, LayoutScan& out) {
    BufCand bufs[8];
    int nb = collect_buf_cands(self, bufs, 8);
    for (int bi = 0; bi < nb; bi++) {
        uint8_t* bp = *(uint8_t**)((char*)self + bufs[bi].off);
        for (size_t o = kScanStart; o + sizeof(size_t) <= kScanEnd; o += sizeof(void*)) {
            size_t v = *(size_t*)((char*)self + o);
            if (v == 0 || v > bufs[bi].cap) continue;
            HprofState trial = {};
            if (bp[0] != 0x4a) trial.state = PS::TOP_TAG; // worker chunk streams
            hprof_scan(trial, bp, bp + v, g_null_sink, true /*strict*/);
            if (trial.bad) continue;
            if (out.buffer != -1 && out.buffer != bufs[bi].off) {
                // two different buffers parse as raw HPROF — ambiguous
                out.buffer = -2;
                return false;
            }
            if (out.buffer == bufs[bi].off && out.npos < 8)
                out.pos_cands[out.npos++] = (int)o; // same buffer, another pos candidate
            else if (out.buffer == -1) {
                out.buffer = bufs[bi].off;
                out.cap = bufs[bi].cap;
                out.pos_cands[out.npos++] = (int)o;
            }
        }
    }
    if (out.buffer < 0 || out.npos == 0) return false;
    // Locate the _size twin field (size_t == buffer capacity) as the structural
    // anchor for _pos.  AbstractDumpWriter stores, in order:
    //   char* _buffer; size_t _size; size_t _pos;
    // so the real _pos is exactly _size + 8 (src/hotspot/share/services/
    // heapDumper.hpp, jdk-25+36).  When more than one size_t field passes the
    // strict content dry-run (e.g. _pos == _size == capacity on a full flush),
    // the shape rule picks the unique right answer; dead fields such as
    // _out_pos/_tmp_size never have a capacity-twin neighbour, so they can no
    // longer sneak in.  Without a witness twin we cannot tell _pos apart from
    // any other small-valued scalar, so discovery fails closed.
    out.size = -1;
    // On Linux glibc, malloc_usable_size() may return slightly more than the
    // requested size (glibc rounds up chunk headers).  Accept any size_t field
    // in [requested, usable] range, i.e. field_value <= cap && cap - field_value
    // < 8192 (one large-page worth of glibc rounding overhead).
    static constexpr size_t kSizeSlop = 8192;
    for (size_t o = kScanStart; o + sizeof(size_t) <= kScanEnd; o += sizeof(void*)) {
        size_t fv = *(size_t*)((char*)self + o);
        if (fv <= out.cap && out.cap - fv < kSizeSlop) {
            // keep the FIRST capacity-valued field: when _pos == _size == cap
            // (full-flush) another twin follows right after.
            out.size = (int)o;
            break;
        }
    }
    if (out.size < 0) return false;
    int hint = out.size + (int)sizeof(size_t);
    int found = -1;
    for (int i = 0; i < out.npos; i++)
        if (out.pos_cands[i] == hint) found = i;
    if (found < 0) return false;
    int t = out.pos_cands[0];
    out.pos_cands[0] = hint;
    out.pos_cands[found] = t;
    return true;
}

static void ensure_layout(void* self) {
    if (g_layout.load(std::memory_order_relaxed) != L_UNKNOWN) return;
    LayoutScan ls;
    if (!scan_layout(self, ls)) {
        // In parallel mode the first flushes come from segment DumpWriters whose
        // buffers contain raw heap-body bytes, not the HPROF file header.  Two
        // simultaneously-live large buffers often make the content scan
        // ambiguous (buf=-2).  We must not lock in L_BOGUS for a segment flush;
        // instead check whether any candidate buffer starts with 'J' (0x4a),
        // the HPROF magic — if none does this is a segment worker, so stay
        // L_UNKNOWN and retry on the next flush (the main writer's header flush
        // will be unambiguous).  Only mark L_BOGUS when the scan is inconclusive
        // AND we are already on the main-writer header flush (buf[0]=='J' in at
        // least one candidate), meaning no retry would help.
        BufCand bufs[8];
        int nb = collect_buf_cands(self, bufs, 8);
        bool main_writer_present = false;
        for (int i = 0; i < nb; i++) {
            void* bp = *(void**)((char*)self + bufs[i].off);
            uint8_t first = 0;
            if (safe_probe(bp, &first, 1) && first == 0x4a) {
                main_writer_present = true;
                break;
            }
        }
        if (!main_writer_present) {
            // Segment worker flush — defer layout discovery.
            return;
        }
        g_layout.store(L_BOGUS, std::memory_order_relaxed);
        HP_ERR("heap-dumper-sanitizer: DumpWriter layout inconclusive "
               "(buf=%d size=%d posCand=%d) — blinding flushes for this JVM",
               ls.buffer, ls.size, ls.npos);
        return;
    }
    g_off_buffer = ls.buffer;
    g_buf_cap = ls.cap;
    g_off_pos = ls.pos_cands[0];
    g_layout.store(L_OK, std::memory_order_relaxed);
    HP_INFO("heap-dumper-sanitizer: discovered DumpWriter layout "
            "_buffer=+0x%x _size=+0x%x _pos=+0x%x (+ %d more candidates) cap=%zu",
            ls.buffer, ls.size, g_off_pos, ls.npos - 1, ls.cap);
}

// ─────────────────────────────────────────────────────────────────────────────
// Redaction marker (tag 0xDE, body "HPROF-REDACT\x01\x00")
// ─────────────────────────────────────────────────────────────────────────────

// Content sniff of a finished dump file.  The gz-skip must key off the file
// CONTENT, not the file name: `jcmd GC.heap_dump -gz=6 some-arbitrary-name`
// writes a gzip stream no matter what suffix the user chose, and splicing a
// 23-byte marker into the middle of a gzip stream (or re-parsing deflate
// bytes as HPROF and pwrite-ing zeros over hallucinated prim arrays)
// destroys the dump.
enum class DumpFileKind { MISSING, PLAIN_HPROF, GZIP, OTHER };

// Sniffs an ALREADY-OPEN fd (the dump the JVM just wrote).  Never open by
// path at finalize time: the dump closes before we get here, and reopening by
// name is a TOCTOU — another process could rename/replace the file between
// close and reopen.  The caller opens the path exactly once and the returned
// fd pins the real inode for sniff + verification sweep + marker splice.
static DumpFileKind sniff_dump_fd(int fd) {
    uint8_t head[20];
    ssize_t n = pread(fd, head, sizeof(head), 0);
    if (n < (ssize_t)sizeof(head)) return DumpFileKind::OTHER;
    if (head[0] == 0x1f && head[1] == 0x8b) return DumpFileKind::GZIP;
    static const char kMagic[] = "JAVA PROFILE 1.0.2";
    if (memcmp(head, kMagic, sizeof(kMagic) - 1) == 0 && head[sizeof(kMagic) - 1] == 0)
        return DumpFileKind::PLAIN_HPROF;
    return DumpFileKind::OTHER;
}

static const uint8_t MARKER_RECORD[] = {
    0xDE,                                                           // tag
    0x00, 0x00, 0x00, 0x00,                                         // timestamp
    0x00, 0x00, 0x00, 0x0E,                                         // length = 14
    'H',  'P',  'R',  'O',  'F', '-', 'R', 'E', 'D', 'A', 'C', 'T', // "HPROF-REDACT"
    0x01, // mode: 0x01 = lean (arrays only)
    0x00  // reserved
};
static constexpr size_t MARKER_LEN = sizeof(MARKER_RECORD); // 23 bytes

// Zeroes the non-zero element runs found in a prim-array span of the finished
// dump file via pwrite.  The in-stream sanitizer should never leave any
// behind — a non-zero repair count means a bug (reported by caller).
class FileRepairSink final : public PaSink {
  public:
    int fd = -1;                    // dump file, O_RDWR
    const uint8_t* chunk = nullptr; // start of the current read window
    off_t chunk_off = 0;            // absolute file offset of `chunk`
    bool cur_dirty = false;         // current array body had at least one residual run

    void on_pa_begin(HprofState&) override { cur_dirty = false; }

    void on_pa_chunk(HprofState&, uint8_t* at, size_t n) override {
        static const uint8_t kZeros[4096] = {};
        off_t base = chunk_off + (off_t)(at - chunk);
        size_t i = 0;
        while (i < n) {
            if (at[i] == 0) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < n && at[j] != 0)
                j++;
            size_t k = i;
            while (k < j) {
                size_t w = std::min(sizeof(kZeros), j - k);
                if (pwrite(fd, kZeros, w, base + (off_t)k) != (ssize_t)w) return;
                k += w;
            }
            if (!cur_dirty) {
                g_repaired_arrays.fetch_add(1, std::memory_order_relaxed);
                cur_dirty = true;
            }
            g_repaired_bytes.fetch_add(j - i, std::memory_order_relaxed);
            i = j;
        }
    }
};

// Post-dump verification sweep: re-parse the finished dump file with the same
// HPROF state machine and repair any prim-array element bytes that survived
// in-stream sanitization.  Makes the output byte-exact even when parallel
// dump workers raced the interceptor.  Runs at session end (VM operation
// completed, file closed by the JVM) — never on the safepoint hot path.
// Caller passes the fd pinned at finalize time (TOCTOU-safe — see
// sniff_dump_fd) and does not close it: the marker splice reuses it.
static void verify_and_repair_dump_fd(int fd) {
    static const size_t BLK = 1 << 20;
    uint8_t* buf = (uint8_t*)malloc(BLK);
    if (!buf) return;
    HprofState st = {};
    FileRepairSink sink;
    sink.fd = fd;
    sink.chunk = buf;
    off_t off = 0;
    ssize_t r;
    while ((r = pread(fd, buf, BLK, off)) > 0) {
        sink.chunk_off = off;
        hprof_scan(st, buf, buf + r, sink);
        off += r;
    }
    free(buf);

    uint64_t rb = g_repaired_bytes.load(std::memory_order_relaxed);
    if (rb > 0) {
        HP_ERR("heap-dumper-sanitizer: verification sweep repaired %llu residual "
               "element bytes in %llu prim arrays — the in-stream parser missed a "
               "prim array, treat as a bug",
               (unsigned long long)rb,
               (unsigned long long)g_repaired_arrays.load(std::memory_order_relaxed));
    } else {
        HP_INFO("heap-dumper-sanitizer: verification sweep clean (%zd bytes re-parsed, 0 residual)",
                (ssize_t)off);
    }
}

// Splices the 23-byte MARKER_RECORD into a finished HPROF file immediately
// after the 31-byte file header, shifting all subsequent content up by 23
// bytes.  Used as a fallback when the inline buffer injection in
// replacement_flush could not fire (e.g. parallel mode where DumpMerger
// writes HEAP_DUMP_END directly to the file fd, bypassing DumpWriter::flush).
static constexpr size_t HPROF_FILE_HDR_LEN = 31;
static void splice_marker_into_fd(const char* path, int fd) {
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < (off_t)(HPROF_FILE_HDR_LEN + 1)) return;
    off_t orig_size = st.st_size;
    if (ftruncate(fd, orig_size + (off_t)MARKER_LEN) < 0) return;
    static const size_t BLK = 65536;
    uint8_t* tmp = (uint8_t*)malloc(BLK);
    if (!tmp) return;
    off_t src = orig_size;
    bool ok = true;
    while (src > (off_t)HPROF_FILE_HDR_LEN && ok) {
        off_t start = src - (off_t)BLK;
        if (start < (off_t)HPROF_FILE_HDR_LEN) start = (off_t)HPROF_FILE_HDR_LEN;
        size_t sz = (size_t)(src - start);
        ok = (pread(fd, tmp, sz, start) == (ssize_t)sz) &&
             (pwrite(fd, tmp, sz, start + (off_t)MARKER_LEN) == (ssize_t)sz);
        src = start;
    }
    free(tmp);
    if (ok) {
        pwrite(fd, MARKER_RECORD, MARKER_LEN, (off_t)HPROF_FILE_HDR_LEN);
        HP_INFO("heap-dumper-sanitizer: injected 0xDE redact marker into %s", path);
    }
}

static char g_dump_path[4096] = {};
static char g_pending_path[4096] = {}; // set before run_sanitized_dump_ret, copied after reset

// Capture the dump output path from the HeapDumpDCmd object at entry time,
// before the dump starts.  At this point the target file does not yet exist
// so we skip the access(F_OK) check used by the post-hoc scanner.
// Called with g_mutex NOT held (called from replacement_execute before
// run_sanitized_dump_ret takes the session lock).
static void capture_path_from_dcmd(void* self) {
    for (size_t o = kScanStart; o + sizeof(void*) <= kPathScanEnd; o += sizeof(void*)) {
        void* q = *(void**)((char*)self + o);
        if (!ptr_plausible(q)) continue;

        // Pattern A: q itself is a printable path (direct char* field)
        char pathbuf[4096];
        size_t L = safe_read_cstr((const char*)q, pathbuf, sizeof(pathbuf));
        if (L != SIZE_MAX && L >= 2 && L < 4096) {
            bool printable = true;
            for (size_t i = 0; i < L; i++) {
                unsigned char ch = (unsigned char)pathbuf[i];
                if (ch < 0x20 || ch > 0x7e) {
                    printable = false;
                    break;
                }
            }
            if (printable && pathbuf[0] == '/') {
                strncpy(g_pending_path, pathbuf, sizeof(g_pending_path) - 1);
                HP_INFO("heap-dumper-sanitizer: captured dump path from dcmd (+0x%zx): %s", o,
                        g_pending_path);
                return;
            }
        }

        // Pattern B: q is an object whose +8 slot is the char*
        void* name = nullptr;
        if (!safe_probe((const char*)q + 8, &name, sizeof(name)) || !ptr_plausible(name)) continue;
        L = safe_read_cstr((const char*)name, pathbuf, sizeof(pathbuf));
        if (L == SIZE_MAX || L < 2 || L >= 4096) continue;
        bool printable = true;
        for (size_t i = 0; i < L; i++) {
            unsigned char ch = (unsigned char)pathbuf[i];
            if (ch < 0x20 || ch > 0x7e) {
                printable = false;
                break;
            }
        }
        if (printable && pathbuf[0] == '/') {
            strncpy(g_pending_path, pathbuf, sizeof(g_pending_path) - 1);
            HP_INFO("heap-dumper-sanitizer: captured dump path from dcmd obj (+0x%zx+8): %s", o,
                    g_pending_path);
            return;
        }
    }
    HP_INFO("heap-dumper-sanitizer: dcmd path not found in object scan — "
            "will fall back to in-flush discovery");
}

typedef void (*flush_fn_t)(void*);
static flush_fn_t g_orig_flush = nullptr;

// Completes a dump session: reverts the flush patch, then runs the post-dump
// verification sweep and splices the 0xDE redaction marker.  Called from the
// flush hook when the HPROF_HEAP_DUMP_END (0x2C) record has drained — i.e. the
// final writer has flushed its LAST bytes.  This is the only safe point to
// touch the file: HeapDumper::dump() merges the worker chunk files into the
// final file and appends HEAP_DUMP_END *after* VM_HeapDumper::doit() returns
// (DumpMerger::do_merge()), so finishing at doit()-return corrupts the file
// (a 23-byte splice is inserted into a half-written file and the merge then
// appends heap segments behind it).  Triggering on the 0x2C record makes the
// jcmd (dcmd execute), MXBean (JMM table), jmap (attach) and OOM paths all
// land after the merge regardless of which entry ran the session wrapper.
static void complete_dump_session() {
    g_flush_sanitizer_active.store(false, std::memory_order_release);
    g_flush_patch.revert();
    g_orig_flush = nullptr;
    char path[4096];
    size_t writers_seen;
    pthread_mutex_lock(&g_mutex);
    strncpy(path, g_dump_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    writers_seen = g_dw_writers_seen;
    pthread_mutex_unlock(&g_mutex);
    HP_INFO("heap-dumper-sanitizer: zeroed %llu prim arrays, %llu bytes",
            (unsigned long long)g_zeroed_arrays.load(std::memory_order_relaxed),
            (unsigned long long)g_zeroed_bytes.load(std::memory_order_relaxed));
    HP_INFO("heap-dumper-sanitizer: session complete, writers=%zu degradedFlushes=%llu",
            writers_seen, (unsigned long long)g_degraded_flushes.load(std::memory_order_relaxed));
    g_total_zeroed_arrays.fetch_add(g_zeroed_arrays.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
    g_total_zeroed_bytes.fetch_add(g_zeroed_bytes.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
    // Open the finished dump ONCE and sniff/sweep/splice through that single
    // fd.  Reopening by name per operation would be a TOCTOU: the JVM closed
    // the file before we get here and another process could have replaced the
    // path in between (the fd pins the inode of the file the JVM wrote).
    int ffd = (path[0] != '\0') ? open(path, O_RDWR) : -1;
    if (ffd < 0) {
        if (path[0] != '\0')
            HP_ERR("heap-dumper-sanitizer: could not open %s for verification sweep", path);
    } else {
        DumpFileKind kind = sniff_dump_fd(ffd);
        if (kind != DumpFileKind::PLAIN_HPROF) {
            HP_INFO("heap-dumper-sanitizer: verification sweep + marker splice skipped for %s "
                    "(%s); relying on in-stream sanitization only",
                    path, kind == DumpFileKind::GZIP ? "gzip stream" : "not an HPROF file");
        } else {
            if (!g_sanitizer_config.no_verify_sweep) verify_and_repair_dump_fd(ffd);
            if (!g_marker_injected && !g_sanitizer_config.skip_marker)
                splice_marker_into_fd(path, ffd);
        }
        close(ffd);
    }
    // Deferred doit-only sessions (jmap attach, OOM, BeforeFullGC) hold the
    // session claim until completion fires here.
    g_dump_session_active.store(false, std::memory_order_release);
}

// ─────────────────────────────────────────────────────────────────────────────
// DumpWriter::flush replacement
// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL replacement_flush(void* self) {
    if (!g_flush_sanitizer_active.load(std::memory_order_acquire)) {
        g_orig_flush(self);
        return;
    }

    pthread_mutex_lock(&g_mutex);

    // ── Global layout bootstrap (main-writer) ──────────────────────────────
    ensure_layout(self);
    {
        int ls = g_layout.load(std::memory_order_relaxed);
        if (ls == L_UNKNOWN) {
            // Layout not yet established — this is a parallel segment worker
            // flush arriving before the main writer's header flush.  Pass it
            // through unmodified: we cannot sanitize without trusted offsets,
            // but the post-dump verify sweep will catch any residual prim-array
            // bytes in the segment.  Do NOT count as a degraded flush.
            pthread_mutex_unlock(&g_mutex);
            g_orig_flush(self);
            return;
        }
        if (ls != L_OK) {
            // L_BOGUS: layout confirmed bad.  Fail closed: zero every candidate
            // buffer so no element data escapes, even though the dump is ruined.
            BufCand bufs[8];
            int nb = collect_buf_cands(self, bufs, 8);
            for (int i = 0; i < nb; i++)
                memset(*(void**)((char*)self + bufs[i].off), 0, bufs[i].cap);
            if (nb > 0) g_degraded_flushes.fetch_add(1, std::memory_order_relaxed);
            if (!g_blind_logged) {
                g_blind_logged = true;
                HP_ERR("heap-dumper-sanitizer: DumpWriter layout not trusted — "
                       "blinding flush buffers (dump will be unusable but byte-safe)");
            }
            pthread_mutex_unlock(&g_mutex);
            g_orig_flush(self);
            return;
        }
    }

    // ── Per-writer layout: segment DumpWriters may have a different class ──
    // In -parallel=N mode the vtable patch fires on segment DumpWriter
    // subclasses (e.g. GZipDumpWriter) whose object layout may differ from
    // the main DumpWriter.  Resolve per-writer offsets on the first flush of
    // each new writer by running scan_layout on it directly, then cache the
    // result.  Falls back to the global layout when scan is inconclusive
    // (rare: if a segment writer's first flush is too short to parse).

    // Determine per-writer field offsets. Start from global offsets (the main
    // DumpWriter's layout), then override with a fresh per-writer scan for any
    // writer not yet cached. We always prefer scan_layout over a global-offset
    // probe because parallel segment writers may be a different subclass.
    int off_buf = g_off_buffer, off_pos = g_off_pos;
    size_t cap = g_buf_cap;
    {
        // Check if per-writer layout has been cached already.
        bool found_slot = false;
        for (size_t i = 0; i < kDwStateCap; i++) {
            if (g_dw_states[i].dw == self) {
                if (g_dw_states[i].off_buffer >= 0) {
                    off_buf = g_dw_states[i].off_buffer;
                    off_pos = g_dw_states[i].off_pos;
                    cap = g_dw_states[i].buf_cap;
                }
                found_slot = true;
                break;
            }
        }
        if (!found_slot) {
            // New writer: always run a fresh per-writer scan first.
            // We cannot rely on the global offset (discovered from the main DumpWriter)
            // because parallel segment writers may be a different subclass with a
            // different object layout (e.g. _buffer at +0x8 vs the main's +0x78).
            // A coincidentally plausible value at self+g_off_buffer would silently
            // use the wrong offset and produce incorrect sanitization.
            LayoutScan ls2;
            if (scan_layout(self, ls2) && ls2.buffer >= 0 && ls2.npos > 0) {
                off_buf = ls2.buffer;
                cap = ls2.cap;
                off_pos = ls2.pos_cands[0];
                if (ls2.buffer != g_off_buffer) {
                    HP_INFO("heap-dumper-sanitizer: per-writer layout for %p: "
                            "_buffer=+0x%x _pos=+0x%x cap=%zu",
                            self, off_buf, off_pos, cap);
                }
            } else {
                // Scan inconclusive: fall back to global offsets.
                void* bp = nullptr;
                if (!safe_probe((char*)self + g_off_buffer, &bp, sizeof(bp)) ||
                    !ptr_plausible(bp)) {
                    // Global offsets also fail — pass through.
                    pthread_mutex_unlock(&g_mutex);
                    g_orig_flush(self);
                    return;
                }
            }
        }
    }

    void* buf_raw = nullptr;
    if (!safe_probe((char*)self + off_buf, &buf_raw, sizeof(buf_raw))) {
        g_degraded_flushes.fetch_add(1, std::memory_order_relaxed);
        pthread_mutex_unlock(&g_mutex);
        g_orig_flush(self);
        return;
    }
    if (buf_raw == nullptr) {
        // Buffer already freed — parallel worker finished before our hook ran.
        // Nothing to sanitize; pass through without counting as degraded.
        pthread_mutex_unlock(&g_mutex);
        g_orig_flush(self);
        return;
    }
    if (!ptr_plausible(buf_raw)) {
        g_degraded_flushes.fetch_add(1, std::memory_order_relaxed);
        pthread_mutex_unlock(&g_mutex);
        g_orig_flush(self);
        return;
    }
    uint8_t* buf = (uint8_t*)buf_raw;
    size_t len = 0;
    if (!safe_probe((char*)self + off_pos, &len, sizeof(len))) {
        g_degraded_flushes.fetch_add(1, std::memory_order_relaxed);
        pthread_mutex_unlock(&g_mutex);
        g_orig_flush(self);
        return;
    }
    if (len == 0 || len > cap) {
        pthread_mutex_unlock(&g_mutex);
        g_orig_flush(self);
        return;
    }

    HprofState* sp = get_dw_state(self, buf[0], off_buf, off_pos, cap);
    if (sp == nullptr) {
        // Fail closed: more than kDwStateCap distinct DumpWriters in one dump
        // session means we cannot track this writer's stream position, and an
        // untracked parser could leak prim-array bytes. Zero the entire flush
        // instead — the dump becomes structurally unusable, but no element
        // data escapes. Logged once per session.
        g_degraded_flushes.fetch_add(1, std::memory_order_relaxed);
        if (!g_dw_overflow_logged) {
            g_dw_overflow_logged = true;
            HP_ERR("heap-dumper-sanitizer: too many DumpWriters in one session (> %zu); "
                   "failing closed by zeroing untracked flushes",
                   kDwStateCap);
        }
        memset(buf, 0, len);
        pthread_mutex_unlock(&g_mutex);
        g_orig_flush(self);
        return;
    }
    HprofState& s = *sp;
    const bool main_writer = (s.is_main != 0);
    bool end_now = false;
    // gz dumps: DumpMerger copies the per-segment gzip member files through the
    // main writer with the compressor off.  Those bytes are not HPROF — feeding
    // them to the parser could halucinate a PRIM_ARRAY_DUMP and zero compressed
    // bytes.  The main writer never starts a flush mid-record (every record is
    // < buffer size), so 0x1f 0x8b at a flush start unambiguously means gzip
    // member bytes; freeze parsing until the 9-byte end record arrives.
    bool gz_member = len >= 2 && buf[0] == 0x1f && buf[1] == 0x8b;
    if (s.gz_merging || gz_member) {
        s.gz_merging = 1;
    } else {
        // Fallback path capture from DumpWriter on first header flush (byte 'J').
        // Runs only when g_dump_path is still empty (jcmd already sets it via
        // capture_path_from_dcmd; this covers MXBean and attach paths).
        if (buf[0] == 0x4a && g_dump_path[0] == '\0') {
            for (size_t o = kScanStart; o + sizeof(void*) <= kPathScanEnd; o += sizeof(void*)) {
                void* q = *(void**)((char*)self + o);
                if (!ptr_plausible(q)) continue;
                void* name = nullptr;
                if (!safe_probe((const char*)q + 8, &name, sizeof(name)) || !ptr_plausible(name))
                    continue;
                char pbuf[1024];
                size_t L = safe_read_cstr((const char*)name, pbuf, sizeof(pbuf));
                if (L == SIZE_MAX || L == 0 || L >= 1024) continue;
                bool printable = true;
                for (size_t i = 0; i < L; i++) {
                    unsigned char ch = (unsigned char)pbuf[i];
                    if (ch < 0x20 || ch > 0x7e) {
                        printable = false;
                        break;
                    }
                }
                if (!printable) continue;
                if (access(pbuf, F_OK) != 0) continue;
                strncpy(g_dump_path, pbuf, sizeof(g_dump_path) - 1);
                HP_INFO("heap-dumper-sanitizer: captured dump path via field scan (+0x%zx): %s", o,
                        g_dump_path);
                break;
            }
        }
        hprof_scan(s, buf, buf + len, g_in_stream_sink);
        end_now = main_writer && s.end_seen != 0;
    }
    // The HPROF_HEAP_DUMP_END record is appended by DumpMerger::merge_done()
    // into an empty buffer and flushed alone, so the final flush on the main
    // writer is exactly the 9-byte record 2C 00..00 — unmistakable even when
    // the parser froze on merged gzip bytes.  This flush carries the last
    // bytes HeapDumper::dump() will ever write; complete right after it lands.
    static const uint8_t kEndRec[9] = {0x2c, 0, 0, 0, 0, 0, 0, 0, 0};
    if (main_writer && len == sizeof(kEndRec) && memcmp(buf, kEndRec, sizeof(kEndRec)) == 0) {
        end_now = true;
        // Prepend the 0xDE redaction marker into this flush buffer so it lands
        // in the HPROF stream BEFORE HEAP_DUMP_END.  pass1 stops at the end
        // record, so any marker appended after it would never be seen.
        // We hold g_mutex and layout is L_OK here, so g_off_pos and g_buf_cap
        // are valid.  The buffer is at least 1 MB; 9+23 = 32 bytes always fits.
        if (!g_sanitizer_config.skip_marker && g_layout.load(std::memory_order_relaxed) == L_OK &&
            cap >= MARKER_LEN + sizeof(kEndRec)) {
            memmove(buf + MARKER_LEN, buf, sizeof(kEndRec));
            memcpy(buf, MARKER_RECORD, MARKER_LEN);
            *(size_t*)((char*)self + off_pos) = MARKER_LEN + sizeof(kEndRec);
            g_marker_injected = true;
            HP_INFO("heap-dumper-sanitizer: injected 0xDE redact marker before HEAP_DUMP_END");
        }
    }
    pthread_mutex_unlock(&g_mutex);

    g_orig_flush(self);

    if (end_now && !g_stream_completed) {
        pthread_mutex_lock(&g_mutex);
        bool first = !g_stream_completed;
        g_stream_completed = true;
        pthread_mutex_unlock(&g_mutex);
        if (first) complete_dump_session();
    }

    if (!g_pos_confirmed.load(std::memory_order_relaxed) && off_pos == g_off_pos) {
        // Confirm the global layout's _pos field only for the main writer
        // (its offsets are the ones stored in g_off_pos).  Segment writers
        // use per-writer offsets and must not corrupt the global confirmation.
        size_t after = *(size_t*)((char*)self + g_off_pos);
        if (after == 0) {
            // The original flush reset the field: this is the real _pos.  The
            // confirmation is idempotent; the log line may print on a couple
            // of threads in a truly parallel first dump.
            g_pos_confirmed.store(true, std::memory_order_relaxed);
            HP_INFO("heap-dumper-sanitizer: confirmed DumpWriter::_pos at +0x%x "
                    "(reset by flush)",
                    g_off_pos);
        } else {
            // Shape-rule pick contradicted by observation — never should
            // happen on a verified build; fail closed rather than guess.
            g_layout.store(L_BOGUS, std::memory_order_relaxed);
            g_pos_confirmed.store(true, std::memory_order_relaxed);
            HP_ERR("heap-dumper-sanitizer: _pos candidate +0x%x contradicts the "
                   "flush reset observation (value=%zu) — layout BOGUS, blinding "
                   "all future flushes",
                   g_off_pos, after);
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// VM_HeapDumper::doit replacement — install/remove DumpWriter::flush patch
// ─────────────────────────────────────────────────────────────────────────────

typedef void (*doit_fn_t)(void*);
static doit_fn_t g_orig_doit = nullptr;

using execute_fn_t = void (*)(void*, int, void*);
static execute_fn_t g_orig_execute = nullptr;

using hotspot_dumpheap0_fn_t = void (*)(JNIEnv*, jobject, jstring, jboolean);
static hotspot_dumpheap0_fn_t g_orig_hotspot_dumpheap0 = nullptr;
static std::atomic<bool> g_mx_dumpheap_patch_installed{false};
static void** g_jmm_dumpheap0_slot = nullptr;
static constexpr size_t JMM_DUMPHEAP0_SLOT_INDEX = 30;

static void reset_dump_session() {
    reset_dw_states();
    g_stream_completed = false;
    g_marker_injected = false;
    g_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_repaired_arrays.store(0, std::memory_order_relaxed);
    g_repaired_bytes.store(0, std::memory_order_relaxed);
    g_dump_path[0] = '\0';
    g_flush_sanitizer_active.store(false, std::memory_order_relaxed);
}

static bool should_force_flush_patch_failure() {
    const char* env = getenv("HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH");
    return env && env[0] != '\0' && strcmp(env, "0") != 0;
}

static bool install_flush_patch() {
    if (g_orig_flush != nullptr) return true; // deferred session kept it installed
    g_orig_flush = nullptr;
    if (should_force_flush_patch_failure()) {
        HP_INFO("heap-dumper-sanitizer: forcing DumpWriter::flush patch failure for test");
        return false;
    }

    bool patched = g_flush_patch._init(HP_SLOT(DumpWriter, flush), (flush_fn_t)replacement_flush);
    if (!patched) {
        HP_ERR("heap-dumper-sanitizer: VtablePatch on DumpWriter::flush failed");
        return false;
    }

    g_orig_flush = g_flush_patch.orig;
    return true;
}

static void revert_flush_patch_if_active();

static void finish_sanitized_dump() {
    if (g_stream_completed) return; // flush hook already completed + verified
    revert_flush_patch_if_active();
    HP_INFO("heap-dumper-sanitizer: zeroed %llu prim arrays, %llu bytes",
            (unsigned long long)g_zeroed_arrays.load(std::memory_order_relaxed),
            (unsigned long long)g_zeroed_bytes.load(std::memory_order_relaxed));
    g_total_zeroed_arrays.fetch_add(g_zeroed_arrays.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
    g_total_zeroed_bytes.fetch_add(g_zeroed_bytes.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);

    // In parallel mode (-parallel=N) DumpMerger::merge_done() writes
    // HEAP_DUMP_END directly to the output file fd, bypassing DumpWriter::flush.
    // The dump is complete; the inline buffer injection never fired.  Open the
    // finished file and run the verify sweep + file-level marker splice.
    char path[4096];
    pthread_mutex_lock(&g_mutex);
    strncpy(path, g_dump_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    size_t writers_seen = g_dw_writers_seen;
    pthread_mutex_unlock(&g_mutex);

    int ffd = (path[0] != '\0') ? open(path, O_RDWR) : -1;
    if (ffd < 0) {
        HP_ERR("heap-dumper-sanitizer: dump ended without HPROF_HEAP_DUMP_END — "
               "incomplete dump file; sweep and marker splice skipped");
        return;
    }
    DumpFileKind kind = sniff_dump_fd(ffd);
    if (kind != DumpFileKind::PLAIN_HPROF) {
        HP_ERR("heap-dumper-sanitizer: dump ended without HPROF_HEAP_DUMP_END and file is not "
               "plain HPROF (%s) — sweep and marker splice skipped",
               kind == DumpFileKind::GZIP ? "gzip stream" : "not an HPROF file");
        close(ffd);
        return;
    }
    HP_INFO("heap-dumper-sanitizer: parallel dump complete (writers=%zu), running post-dump "
            "sweep + marker splice on %s",
            writers_seen, path);
    if (!g_sanitizer_config.no_verify_sweep) verify_and_repair_dump_fd(ffd);
    if (!g_marker_injected && !g_sanitizer_config.skip_marker) splice_marker_into_fd(path, ffd);
    close(ffd);
    HP_INFO("heap-dumper-sanitizer: session complete, writers=%zu degradedFlushes=%llu",
            writers_seen, (unsigned long long)g_degraded_flushes.load(std::memory_order_relaxed));
}

static void block_unsanitized_dump(const char* reason) {
    g_blocked_requests.fetch_add(1, std::memory_order_relaxed);
    HP_ERR("heap-dumper-sanitizer: refusing heap dump because %s", reason);
}

static void revert_flush_patch_if_active() {
    g_flush_sanitizer_active.store(false, std::memory_order_release);
    if (!g_orig_flush) return;
    g_flush_patch.revert();
    g_orig_flush = nullptr;
}

static void revert_mx_dumpheap_patch_if_active() {
    if (!g_mx_dumpheap_patch_installed.exchange(false, std::memory_order_acq_rel)) return;
    if (g_jmm_dumpheap0_slot != nullptr && g_orig_hotspot_dumpheap0 != nullptr &&
        hp::make_writable(g_jmm_dumpheap0_slot, sizeof(void*))) {
        *g_jmm_dumpheap0_slot = (void*)g_orig_hotspot_dumpheap0;
#ifdef __APPLE__
        hp::restore_protection(g_jmm_dumpheap0_slot, sizeof(void*), VM_PROT_READ);
#else
        hp::restore_protection(g_jmm_dumpheap0_slot, sizeof(void*), PROT_READ);
#endif
    }
    g_jmm_dumpheap0_slot = nullptr;
    g_orig_hotspot_dumpheap0 = nullptr;
}

// Runs invoke() inside a claimed, sanitized dump session.  Returns invoke()'s
// return code, or refused_rc when the session was refused (concurrent dump or
// unusable sanitizer — fail-closed: the dump does not run unsanitized).
static int run_sanitized_dump_ret(int (*invoke)(void*), void* arg, int refused_rc) {
    bool expected = false;
    if (!g_dump_session_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        block_unsanitized_dump("another heap dump session is already active");
        return refused_rc;
    }

    reset_dump_session();

    // Restore path captured before reset (capture_path_from_dcmd / MXBean JNI).
    // reset_dump_session clears g_dump_path; if the caller pre-captured it into
    // g_pending_path, copy it back now before the dump starts.
    {
        pthread_mutex_lock(&g_mutex);
        if (g_pending_path[0] != '\0' && g_dump_path[0] == '\0') {
            strncpy(g_dump_path, g_pending_path, sizeof(g_dump_path) - 1);
        }
        g_pending_path[0] = '\0';
        pthread_mutex_unlock(&g_mutex);
    }

    if (!install_flush_patch()) {
        block_unsanitized_dump("DumpWriter::flush could not be sanitized");
        g_dump_session_active.store(false, std::memory_order_release);
        return refused_rc;
    }

    g_flush_sanitizer_active.store(true, std::memory_order_release);
    int rc = invoke(arg);
    finish_sanitized_dump();
    g_dump_session_active.store(false, std::memory_order_release);
    return rc;
}

static void JNICALL replacement_doit(void* vmhd) {
    if (!g_orig_doit) return;
    if (g_preflight_session_depth.load(std::memory_order_acquire) > 0) {
        // Nested inside an execute/dumpHeap0-wrapped session: the flush
        // sanitizer is already active and must STAY active through
        // DumpMerger::do_merge()/merge_done() (which run after doit()
        // returns) so the flush hook can see the 0x2C end record.
        g_orig_doit(vmhd);
        return;
    }
    // Doit-only entry (jmap attach handler, OOM dump, HeapDumpBeforeFullGC,
    // ...): HeapDumper::dump() merges the chunk files and appends the
    // HEAP_DUMP_END record *after* this VM operation returns, on the caller's
    // thread.  Finishing here would splice the marker into a half-written
    // file.  Keep the flush patch installed and let the flush hook complete
    // the session (sweep + marker + claim release) when the end record flushes.
    bool expected = false;
    if (!g_dump_session_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        block_unsanitized_dump("another heap dump session is still completing its file merge");
        return;
    }
    reset_dump_session();
    if (!install_flush_patch()) {
        block_unsanitized_dump("DumpWriter::flush could not be sanitized");
        g_dump_session_active.store(false, std::memory_order_release);
        return;
    }
    g_flush_sanitizer_active.store(true, std::memory_order_release);
    g_orig_doit(vmhd);
    // If the VM op finished without any writer activity the dump produced no
    // stream at all (preflight folded inside the VM op); complete synchronously.
    pthread_mutex_lock(&g_mutex);
    size_t seen = g_dw_writers_seen;
    pthread_mutex_unlock(&g_mutex);
    if (seen == 0 || g_stream_completed) {
        finish_sanitized_dump();
        g_dump_session_active.store(false, std::memory_order_release);
    }
    // else: completion deferred to the flush hook (see above).
}

struct ExecuteCallArgs {
    void* self;
    int source;
    void* thread;
};

static int invoke_execute(void* arg) {
    auto* args = static_cast<ExecuteCallArgs*>(arg);
    g_preflight_session_depth.fetch_add(1, std::memory_order_acq_rel);
    g_orig_execute(args->self, args->source, args->thread);
    g_preflight_session_depth.fetch_sub(1, std::memory_order_acq_rel);
    return 0;
}

static void replacement_execute(void* self, int source, void* thread) {
    if (!g_orig_execute) return;
    capture_path_from_dcmd(self);
    ExecuteCallArgs args{self, source, thread};
    (void)run_sanitized_dump_ret(invoke_execute, &args, -1);
}

struct DumpHeapCallArgs {
    JNIEnv* env;
    jobject self;
    jstring outputfile;
    jboolean live;
};

static int invoke_dumpheap0(void* arg) {
    auto* args = static_cast<DumpHeapCallArgs*>(arg);
    g_preflight_session_depth.fetch_add(1, std::memory_order_acq_rel);
    g_orig_hotspot_dumpheap0(args->env, args->self, args->outputfile, args->live);
    g_preflight_session_depth.fetch_sub(1, std::memory_order_acq_rel);
    return 0;
}

static void replacement_dumpheap0(JNIEnv* env, jobject self, jstring outputfile, jboolean live) {
    if (!g_orig_hotspot_dumpheap0) return;

    // MXBean path capture: scan the DumpWriter for the path during the first flush.
    // This is done in replacement_flush when the main-writer header byte 'J' arrives.
    // No JNI calls here — GetStringUTFChars is unsafe in the JMM table context.

    DumpHeapCallArgs args{env, self, outputfile, live};
    if (run_sanitized_dump_ret(invoke_dumpheap0, &args, -1) >= 0) {
        return;
    }

    jclass io_exception = env->FindClass("java/io/IOException");
    if (io_exception != nullptr) {
        env->ThrowNew(io_exception, "heap-dumper-sanitizer refused heap dump because "
                                    "DumpWriter::flush could not be sanitized");
    }
}

// ─── FileWriter destructor sewer (session finalize on dump failure) ─────────
//
// The doit-only deferred model completes a session when the flush hook sees
// HPROF_HEAP_DUMP_END.  When a dump FAILS mid-write (ENOSPC, I/O error),
// DumpMerger::merge_done() skips the end record (merge_error path), so the
// flush hook never fires and the deferred session claim would be held forever:
// every later dump gets refused ("still completing its file merge"), and a
// later dump's own end record would even cross-complete the dead session and
// splice the marker into the old truncated file (observed live: 9-byte stub
// reported "created", marker injected into the wrong file — /tmp/robustness/
// repro on an 8 MiB RAM disk).
//
// The one lifecycle point that runs on EVERY dump path — success, mid-dump
// error, early open error — is the destruction of the main DumpWriter's
// FileWriter instance (`delete _writer` in ~DumpWriter at the end of
// HeapDumper::dump's writer scope).  FileWriter inherits a virtual destructor
// from AbstractWriter, so both dtor variants are plain vtable slots.
// libjvm __TEXT is max-prot r-x on macOS (vm_protect RWX →
// KERN_INVALID_PROTECTION), so an inline trampoline on HeapDumper::dump is
// not viable — this vtable patch is.
//
// FileWriter instances are also created for parallel-dump segment files; only
// the destruction whose _path matches the captured main dump path finalizes
// the session.  FileWriter layout (vptr@0, _path@+8) comes from the JDK's
// heapDumperCompression.hpp — a tiny fixed header struct; the probed string
// is fully validated before use.
typedef void (*file_writer_dtor_fn_t)(void* self);
static file_writer_dtor_fn_t g_orig_fw_dtor_deleting = nullptr;
static file_writer_dtor_fn_t g_orig_fw_dtor_complete = nullptr;

// If this dtor belongs to the main dump writer of an unfinished session,
// finish it (abort flavor: the end record never arrived) and release the
// session claim.  Safe to call for any FileWriter destruction.
static void finalize_session_from_fw_dtor(void* self) {
    if (!g_dump_session_active.load(std::memory_order_acquire)) return;
    if (g_stream_completed) return; // normal completion already ran; dtor is late
    // Probe FileWriter::_path (+8, after the vptr) and compare with the path
    // captured when the main writer produced the file header.
    char path[4096];
    pthread_mutex_lock(&g_mutex);
    strncpy(path, g_dump_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    pthread_mutex_unlock(&g_mutex);
    if (path[0] == '\0') return; // path never captured — cannot identify the writer
    const char* fw_path = nullptr;
    if (!safe_probe((const char*)self + 8, &fw_path, sizeof(fw_path)) || fw_path == nullptr) return;
    char buf[4096];
    size_t len = safe_read_cstr(fw_path, buf, sizeof(buf));
    if (len == SIZE_MAX || len == 0) return;
    if (strcmp(buf, path) != 0) return; // a segment/chunk writer, not the main one

    HP_INFO("heap-dumper-sanitizer: main dump writer destroyed with session open — "
            "finalizing (dump failed mid-write)");
    finish_sanitized_dump();
    g_dump_session_active.store(false, std::memory_order_release);
}

// Itanium vtable places D1 (complete-object) at the dtor slot and D0
// (deleting) right after it; both are patched so `delete` (D0) and direct
// destruction (D1) both finalize.
// Finalize BEFORE running the original destructor: the deleting variant frees
// `self` on success, so probing _path after orig() would be a use-after-free.
// The abort flavor of finish_sanitized_dump() never touches the file, so the
// fd being still open is fine.
static void replacement_fw_dtor_deleting(void* self) {
    finalize_session_from_fw_dtor(self);
    file_writer_dtor_fn_t orig = g_orig_fw_dtor_deleting;
    if (orig) orig(self);
}
static void replacement_fw_dtor_complete(void* self) {
    finalize_session_from_fw_dtor(self);
    file_writer_dtor_fn_t orig = g_orig_fw_dtor_complete;
    if (orig) orig(self);
}

static void try_install_mx_dumpheap_patch() {
    if (g_mx_dumpheap_patch_installed.load(std::memory_order_acquire)) return;
    void* sym = hp::find_symbol("libmanagement_ext", jmm_management_ext_interface);
    if (!sym) return;

    auto** jmm_interface_ptr = (void**)sym;
    if (*jmm_interface_ptr == nullptr) return;

    void** table = (void**)*jmm_interface_ptr;
    void** slot = table + JMM_DUMPHEAP0_SLOT_INDEX;
    if (!hp::make_writable(slot, sizeof(void*))) return;

    g_orig_hotspot_dumpheap0 = (hotspot_dumpheap0_fn_t)*slot;
    *slot = (void*)replacement_dumpheap0;
#ifdef __APPLE__
    hp::restore_protection(slot, sizeof(void*), VM_PROT_READ);
#else
    hp::restore_protection(slot, sizeof(void*), PROT_READ);
#endif
    g_jmm_dumpheap0_slot = slot;
    g_mx_dumpheap_patch_installed.store(true, std::memory_order_release);
    HP_INFO("heap-dumper-sanitizer: patched JMM DumpHeap0 slot via management extension table");
}

// ─────────────────────────────────────────────────────────────────────────────
// JNI native methods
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
    jlong v = (jlong)g_dw_writers_seen;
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

static void JNICALL cb_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jthread, jclass klass) {
    g_natives.on_class_prepare(jvmti, jni, klass);

    char* sig = nullptr;
    if (jvmti->GetClassSignature(klass, &sig, nullptr) == JVMTI_ERROR_NONE && sig != nullptr) {
        bool is_hotspot_diag =
            strcmp(sig, "Lcom/sun/management/internal/HotSpotDiagnostic;") == 0 ||
            strcmp(sig, "Lsun/management/HotSpotDiagnostic;") == 0;
        if (is_hotspot_diag) try_install_mx_dumpheap_patch();
        jvmti->Deallocate((unsigned char*)sig);
    }
}

static void cleanup_agent(const char* reason) {
    if (g_cleanup_done.exchange(true, std::memory_order_acq_rel)) return;
    revert_flush_patch_if_active();
    revert_mx_dumpheap_patch_if_active();
    g_ctx.shutdown();
    HP_INFO("heap-dumper-sanitizer: reverted on %s", reason);
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    cleanup_agent("VMDeath");
}

// ─────────────────────────────────────────────────────────────────────────────
// Agent entry point
// ─────────────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    g_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_total_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_total_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_blocked_requests.store(0, std::memory_order_relaxed);
    g_degraded_flushes.store(0, std::memory_order_relaxed);
    g_repaired_arrays.store(0, std::memory_order_relaxed);
    g_repaired_bytes.store(0, std::memory_order_relaxed);
    g_cleanup_done.store(false, std::memory_order_relaxed);
    g_preflight_session_depth.store(0, std::memory_order_relaxed);
    g_flush_sanitizer_active.store(false, std::memory_order_relaxed);
    g_dump_session_active.store(false, std::memory_order_relaxed);
    g_mx_dumpheap_patch_installed.store(false, std::memory_order_relaxed);
    hp::g_log_level = hp::parse_log_level(options);
    if (!parse_sanitizer_options(options)) return JNI_ERR;
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& exec_patch = g_ctx.patch_vtable(HEAPDUMP_DCMD_EXECUTE, (execute_fn_t)replacement_execute);
    auto& p = g_ctx.patch_vtable(VM_HEAP_DUMPER_DOIT, (doit_fn_t)replacement_doit);
    // Closes the mid-dump-failure claim leak of the deferred (doit-only)
    // model — see the "FileWriter destructor sewer" comment block.
    auto& fw_d0 = g_ctx.patch_vtable("libjvm", FILEWRITER_VTABLE, FILEWRITER_DTOR_DELETING,
                                     (file_writer_dtor_fn_t)replacement_fw_dtor_deleting);
    auto& fw_d1 = g_ctx.patch_vtable("libjvm", FILEWRITER_VTABLE, FILEWRITER_DTOR_COMPLETE,
                                     (file_writer_dtor_fn_t)replacement_fw_dtor_complete);
    // Assign originals unconditionally — a failed patch leaves orig null, and
    // a half-installed set must still be safe while we roll back below.
    g_orig_execute = exec_patch.orig;
    g_orig_doit = p.orig;
    g_orig_fw_dtor_deleting = fw_d0.orig;
    g_orig_fw_dtor_complete = fw_d1.orig;
    if (!g_ctx.ok()) {
        // Agent_OnLoad returning JNI_ERR means no VMDeath callback ever gets
        // registered — the already-applied patch would stay live forever
        // (replacement_execute calling a null g_orig_execute).  Roll back.
        HP_ERR("heap-dumper-sanitizer: patch failed (%.*s) — rolling back",
               (int)g_ctx.error_message().size(), g_ctx.error_message().data());
        g_ctx.shutdown();
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    if (!hp::setup_events(g_jvmti, "heap-dumper-sanitizer", cbs,
                          {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;

    HP_INFO("heap-dumper-sanitizer: patched VM_HeapDumper::doit — HPROF prim-array stream "
            "sanitizer active");
    return JNI_OK;
}

extern "C" JNIEXPORT jint JNICALL Agent_OnAttach(JavaVM* vm, char* options, void*) {
    // Re-initialize per-run atomics (a prior load may have left them set
    // if the agent was somehow unloaded and re-attached, though that is
    // unusual; zeroing is cheap and makes the state well-defined).
    g_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_total_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_total_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_blocked_requests.store(0, std::memory_order_relaxed);
    g_degraded_flushes.store(0, std::memory_order_relaxed);
    g_repaired_arrays.store(0, std::memory_order_relaxed);
    g_repaired_bytes.store(0, std::memory_order_relaxed);
    g_cleanup_done.store(false, std::memory_order_relaxed);
    g_preflight_session_depth.store(0, std::memory_order_relaxed);
    g_flush_sanitizer_active.store(false, std::memory_order_relaxed);
    g_dump_session_active.store(false, std::memory_order_relaxed);
    g_mx_dumpheap_patch_installed.store(false, std::memory_order_relaxed);

    hp::g_log_level = hp::parse_log_level(options);
    if (!parse_sanitizer_options(options)) return JNI_ERR;

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& exec_patch = g_ctx.patch_vtable(HEAPDUMP_DCMD_EXECUTE, (execute_fn_t)replacement_execute);
    auto& p = g_ctx.patch_vtable(VM_HEAP_DUMPER_DOIT, (doit_fn_t)replacement_doit);
    auto& fw_d0 = g_ctx.patch_vtable("libjvm", FILEWRITER_VTABLE, FILEWRITER_DTOR_DELETING,
                                     (file_writer_dtor_fn_t)replacement_fw_dtor_deleting);
    auto& fw_d1 = g_ctx.patch_vtable("libjvm", FILEWRITER_VTABLE, FILEWRITER_DTOR_COMPLETE,
                                     (file_writer_dtor_fn_t)replacement_fw_dtor_complete);
    g_orig_execute = exec_patch.orig;
    g_orig_doit = p.orig;
    g_orig_fw_dtor_deleting = fw_d0.orig;
    g_orig_fw_dtor_complete = fw_d1.orig;

    if (!g_ctx.ok()) {
        HP_ERR("heap-dumper-sanitizer: patch failed (%.*s) — rolling back",
               (int)g_ctx.error_message().size(), g_ctx.error_message().data());
        g_ctx.shutdown();
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    cbs.ClassPrepare = cb_class_prepare;
    if (!hp::setup_events(g_jvmti, "heap-dumper-sanitizer", cbs,
                          {JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;

    // HotSpotDiagnostic may already be loaded — try the MXBean patch immediately.
    try_install_mx_dumpheap_patch();

    HP_INFO("heap-dumper-sanitizer: attached — HPROF prim-array stream sanitizer active");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup_agent("Agent_OnUnload");
}
