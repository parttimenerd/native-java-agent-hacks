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

// JMM interface struct exported by libmanagement_ext:
HP_CSYM(jmm_management_ext_interface, "jmm_interface_management_ext");
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

// ─────────────────────────────────────────────────────────────────────────────
// Globals
// ─────────────────────────────────────────────────────────────────────────────

static hp::AgentContext g_ctx("heap-dumper-sanitizer");
static jvmtiEnv* g_jvmti = nullptr;

// Standalone patch for DumpWriter::flush — applied/reverted dynamically
// inside replacement_doit, so cannot be owned by g_ctx.
static hp::VtablePatch<void (*)(void*)> g_flush_patch;

static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;

static std::atomic<uint64_t> g_zeroed_arrays{0};
static std::atomic<uint64_t> g_zeroed_bytes{0};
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
    int cp_left = 0;     // constant-pool entries remaining
    int sf_left = 0;     // static field entries remaining
    uint8_t cp_type = 0; // current cp entry type
    uint8_t sf_type = 0; // current static field type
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
};
static DwState g_dw_states[kDwStateCap];
static size_t g_dw_writers_seen = 0;                // distinct writers this session (under g_mutex)
static bool g_dw_overflow_logged = false;           // one overflow log per session (under g_mutex)
static std::atomic<uint64_t> g_degraded_flushes{0}; // whole-buffer zeroed after overflow

// Returns nullptr when the table is full and the writer is unknown; the caller
// then fails closed instead of parsing this writer with another writer's state.
// Must be called with g_mutex held.
static HprofState* get_dw_state(void* dw, uint8_t first_byte) {
    for (size_t i = 0; i < kDwStateCap; i++) {
        if (g_dw_states[i].dw == dw) return &g_dw_states[i].hs;
    }
    for (size_t i = 0; i < kDwStateCap; i++) {
        if (g_dw_states[i].dw == nullptr) {
            g_dw_states[i].dw = dw;
            g_dw_states[i].hs = HprofState{};
            g_dw_writers_seen++;
            // Worker DumpWriters write HPROF segments directly (no file header).
            if (first_byte != 0x4a) {
                g_dw_states[i].hs.state = PS::TOP_TAG;
            }
            return &g_dw_states[i].hs;
        }
    }
    return nullptr;
}

static void reset_dw_states() {
    for (size_t i = 0; i < kDwStateCap; i++) {
        g_dw_states[i].dw = nullptr;
        g_dw_states[i].hs = HprofState{};
    }
    g_dw_writers_seen = 0;
    g_dw_overflow_logged = false;
}

// ─────────────────────────────────────────────────────────────────────────────
// Redaction marker (tag 0xDE, body "HPROF-REDACT\x01\x00")
// ─────────────────────────────────────────────────────────────────────────────

static const uint8_t MARKER_RECORD[] = {
    0xDE,                                                           // tag
    0x00, 0x00, 0x00, 0x00,                                         // timestamp
    0x00, 0x00, 0x00, 0x0E,                                         // length = 14
    'H',  'P',  'R',  'O',  'F', '-', 'R', 'E', 'D', 'A', 'C', 'T', // "HPROF-REDACT"
    0x01, // mode: 0x01 = lean (arrays only)
    0x00  // reserved
};
static constexpr size_t MARKER_LEN = sizeof(MARKER_RECORD); // 23 bytes
static constexpr size_t HPROF_FILE_HDR_LEN = 31;

static void splice_marker_into_file(const char* path) {
    if (!path || !*path) return;
    size_t plen = strlen(path);
    if (plen >= 3 && strcmp(path + plen - 3, ".gz") == 0) return;
    if (plen >= 4 && strcmp(path + plen - 4, ".zip") == 0) return;

    int fd = open(path, O_RDWR);
    if (fd < 0) {
        HP_ERR("heap-dumper-sanitizer: failed to open %s for marker splice", path);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < (off_t)(HPROF_FILE_HDR_LEN + 1)) {
        close(fd);
        return;
    }
    off_t orig_size = st.st_size;

    if (ftruncate(fd, orig_size + (off_t)MARKER_LEN) < 0) {
        close(fd);
        return;
    }

    static const size_t BLK = 65536;
    uint8_t* tmp = (uint8_t*)malloc(BLK);
    if (!tmp) {
        close(fd);
        return;
    }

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

    if (ok) pwrite(fd, MARKER_RECORD, MARKER_LEN, (off_t)HPROF_FILE_HDR_LEN);
    close(fd);
    if (ok) HP_INFO("heap-dumper-sanitizer: injected 0xDE redact marker into %s", path);
}

static char g_dump_path[4096] = {};

// Struct layouts below verified on SapMachine 25 aarch64 by reading back path
// strings and file contents at runtime; neither DumpWriter nor fileWriter is
// in gHotSpotVMStructs:
//   DumpWriter +0x28 : _file_writer (fileWriter*)
//   fileWriter +0x08 : buffer/char* field, +0x18 : write position (size_t)
static void capture_dump_path_if_metadata(void* dw, uint8_t first_byte) {
    if (first_byte != 0x4a) return; // only the metadata DumpWriter
    if (g_dump_path[0]) return;     // already captured
    void* fw = *(void**)((char*)dw + 0x28);
    if (!fw) return;
    const char* name = *(const char**)((char*)fw + 0x08);
    if (!name || !*name) return;
    strncpy(g_dump_path, name, sizeof(g_dump_path) - 1);
}

// ─────────────────────────────────────────────────────────────────────────────
// DumpWriter::flush replacement
// ─────────────────────────────────────────────────────────────────────────────

typedef void (*flush_fn_t)(void*);
static flush_fn_t g_orig_flush = nullptr;

static void JNICALL replacement_flush(void* self) {
    if (!g_flush_sanitizer_active.load(std::memory_order_acquire)) {
        g_orig_flush(self);
        return;
    }

    char* buf = *(char**)((char*)self + 0x08);
    size_t* pos_ptr = (size_t*)((char*)self + 0x18);
    size_t len = *pos_ptr;

    if (!buf || len == 0) {
        g_orig_flush(self);
        return;
    }

    pthread_mutex_lock(&g_mutex);
    HprofState* sp = get_dw_state(self, (uint8_t)buf[0]);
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
    capture_dump_path_if_metadata(self, (uint8_t)buf[0]);

    uint8_t* p = (uint8_t*)buf;
    uint8_t* end = p + len;

    while (p < end) {
        switch (s.state) {

        case PS::FILE_HDR: {
            if (s.counter == 0) {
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
                uint64_t total64 = (uint64_t)count * esz;
                uint32_t total = (total64 > s.top_rem)     ? s.top_rem
                                 : (total64 > 0xFFFFFFFFU) ? 0xFFFFFFFFU
                                                           : (uint32_t)total64;
                s.top_rem -= total;
                s.counter = total;
                if (total > 0 && esz > 0) {
                    g_zeroed_arrays.fetch_add(1, std::memory_order_relaxed);
                    s.state = PS::PA_ELEMS;
                } else {
                    s.state = PS::SEG_SUB;
                }
            }
            break;
        }

        case PS::PA_ELEMS: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            memset(p, 0, eat);
            g_zeroed_bytes.fetch_add(eat, std::memory_order_relaxed);
            p += eat;
            s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        } // switch
    } // while

    pthread_mutex_unlock(&g_mutex);

    g_orig_flush(self);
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
    g_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_dump_path[0] = '\0';
    g_flush_sanitizer_active.store(false, std::memory_order_relaxed);
}

static bool should_force_flush_patch_failure() {
    const char* env = getenv("HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH");
    return env && env[0] != '\0' && strcmp(env, "0") != 0;
}

static bool install_flush_patch() {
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

static void finish_sanitized_dump() {
    g_flush_patch.revert();
    g_flush_sanitizer_active.store(false, std::memory_order_release);
    g_orig_flush = nullptr;
    // g_dump_path and g_dw_writers_seen are written under g_mutex by flush
    // callbacks on dump worker threads; acquire the same mutex here so the
    // session results are visible on this thread.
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
    splice_marker_into_file(path);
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

static bool run_sanitized_dump(void (*invoke)(void*), void* arg) {
    bool expected = false;
    if (!g_dump_session_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        block_unsanitized_dump("another heap dump session is already active");
        return false;
    }

    reset_dump_session();

    if (!install_flush_patch()) {
        block_unsanitized_dump("DumpWriter::flush could not be sanitized");
        g_dump_session_active.store(false, std::memory_order_release);
        return false;
    }

    g_flush_sanitizer_active.store(true, std::memory_order_release);
    invoke(arg);
    finish_sanitized_dump();
    g_dump_session_active.store(false, std::memory_order_release);
    return true;
}

static void JNICALL replacement_doit(void* vmhd) {
    if (!g_orig_doit) return;
    if (g_preflight_session_depth.load(std::memory_order_acquire) > 0) {
        g_flush_sanitizer_active.store(true, std::memory_order_release);
        g_orig_doit(vmhd);
        g_flush_sanitizer_active.store(false, std::memory_order_release);
        return;
    }
    (void)run_sanitized_dump(g_orig_doit, vmhd);
}

struct ExecuteCallArgs {
    void* self;
    int source;
    void* thread;
};

static void invoke_execute(void* arg) {
    auto* args = static_cast<ExecuteCallArgs*>(arg);
    g_preflight_session_depth.fetch_add(1, std::memory_order_acq_rel);
    g_orig_execute(args->self, args->source, args->thread);
    g_preflight_session_depth.fetch_sub(1, std::memory_order_acq_rel);
}

static void replacement_execute(void* self, int source, void* thread) {
    if (!g_orig_execute) return;
    ExecuteCallArgs args{self, source, thread};
    (void)run_sanitized_dump(invoke_execute, &args);
}

struct DumpHeapCallArgs {
    JNIEnv* env;
    jobject self;
    jstring outputfile;
    jboolean live;
};

static void invoke_dumpheap0(void* arg) {
    auto* args = static_cast<DumpHeapCallArgs*>(arg);
    g_preflight_session_depth.fetch_add(1, std::memory_order_acq_rel);
    g_orig_hotspot_dumpheap0(args->env, args->self, args->outputfile, args->live);
    g_preflight_session_depth.fetch_sub(1, std::memory_order_acq_rel);
}

static void replacement_dumpheap0(JNIEnv* env, jobject self, jstring outputfile, jboolean live) {
    if (!g_orig_hotspot_dumpheap0) return;

    DumpHeapCallArgs args{env, self, outputfile, live};
    if (run_sanitized_dump(invoke_dumpheap0, &args)) {
        return;
    }

    jclass io_exception = env->FindClass("java/io/IOException");
    if (io_exception != nullptr) {
        env->ThrowNew(io_exception, "heap-dumper-sanitizer refused heap dump because "
                                    "DumpWriter::flush could not be sanitized");
    }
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
    return (jlong)g_zeroed_arrays.load(std::memory_order_relaxed);
}
static jlong JNICALL n_zeroed_bytes(JNIEnv*, jclass) {
    return (jlong)g_zeroed_bytes.load(std::memory_order_relaxed);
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
    g_blocked_requests.store(0, std::memory_order_relaxed);
    g_degraded_flushes.store(0, std::memory_order_relaxed);
    g_cleanup_done.store(false, std::memory_order_relaxed);
    g_preflight_session_depth.store(0, std::memory_order_relaxed);
    g_flush_sanitizer_active.store(false, std::memory_order_relaxed);
    g_dump_session_active.store(false, std::memory_order_relaxed);
    g_mx_dumpheap_patch_installed.store(false, std::memory_order_relaxed);
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) return JNI_ERR;

    auto& exec_patch = g_ctx.patch_vtable(HEAPDUMP_DCMD_EXECUTE, (execute_fn_t)replacement_execute);
    auto& p = g_ctx.patch_vtable(VM_HEAP_DUMPER_DOIT, (doit_fn_t)replacement_doit);
    // Assign originals unconditionally — a failed patch leaves orig null, and
    // a half-installed set must still be safe while we roll back below.
    g_orig_execute = exec_patch.orig;
    g_orig_doit = p.orig;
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
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);

    HP_INFO("heap-dumper-sanitizer: patched VM_HeapDumper::doit — HPROF prim-array stream "
            "sanitizer active");
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    cleanup_agent("Agent_OnUnload");
}
