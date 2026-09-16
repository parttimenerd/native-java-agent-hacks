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
 *   This works for both plain and -gz=1 compressed dumps because flush()
 *   always holds raw, uncompressed HPROF bytes regardless of whether
 *   GZipCompressor is active.
 *
 * Why DumpWriter::flush rather than FileWriter::write_buf:
 *   FileWriter::write_buf sees compressed bytes when -gz is active, making
 *   HPROF parsing impossible.  DumpWriter::flush sees raw HPROF bytes in both
 *   modes, at the natural flush granularity (buffer full or end-of-dump).
 *
 * Why DumpWriter::flush rather than AbstractDumpWriter::write_raw:
 *   VM_HeapDumper::work() inlines many small writes directly into the
 *   DumpWriter buffer via the write_fast() path, bypassing write_raw's
 *   virtual dispatch.  flush() sees every byte from every path.
 *
 * Outer hook: VtablePatch on VM_HeapDumper::doit (slot 0 of __ZTV13VM_HeapDumper).
 *   On entry: reset HPROF state, install VtablePatch on DumpWriter::flush.
 *   On exit:  revert VtablePatch.
 *
 * Redaction marker:
 *   A top-level HPROF record with tag 0xDE (body "HPROF-REDACT\x01\x00") is
 *   injected into the metadata DumpWriter's buffer right after the 31-byte
 *   file header, matching the format used by hprof-analyzer's hprof-redact
 *   tool.  External tools (MAT, jhat) skip it via the standard length-prefixed
 *   skip path; hprof-analyzer labels the dump as redacted.
 *
 * DumpWriter object layout (from SapMachine 25 aarch64 disassembly):
 *   [dw + 0x08]  _buf       — buffer base pointer (malloc'd 1 MB)
 *   [dw + 0x18]  _pos       — bytes currently in buffer (flush length)
 *   [dw + 0x28]  _writer    — FileWriter* (used in plain mode)
 *   [dw + 0x30]  _compressor — non-null iff -gz is active
 *
 * Threading: the parallel heap dumper can create multiple DumpWriter instances
 *   that flush concurrently.  The mutex serializes access to the shared state
 *   table across concurrent flush calls from different workers.
 *
 * HPROF stream layout:
 *   Top-level: [u1 tag][u4 time_us][u4 length][...data...]
 *   Inside HEAP_DUMP_SEGMENT (0x1c) or HEAP_DUMP (0x0c) data, sub-records:
 *     ROOT_* (0x01-0x09):         fixed sizes
 *     CLASS_DUMP (0x20):          variable
 *     INSTANCE_DUMP (0x21):       [u8 id][u4 serial][u8 class_id][u4 len][len bytes]
 *     OBJ_ARRAY_DUMP (0x22):      [u8 id][u4 serial][u4 count][u8 class_id][count*8]
 *     PRIM_ARRAY_DUMP (0x23):     [u8 id][u4 serial][u4 count][u1 etype][count*esz]
 *       → element bytes zeroed here
 *
 * Parallel dumper: multiple DumpWriter instances write independent HPROF sub-streams.
 *   The metadata DumpWriter starts with the HPROF file header (magic byte 'J' = 0x4a).
 *   Worker DumpWriters start directly with a HEAP_DUMP_SEGMENT record (0x1c).
 *   State is tracked per-DumpWriter pointer.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: Educational sanitizer probe
 */

#include <jvmti.h>
#include <jni.h>
#define HP_ALLOW_RAW_SLOT
#include "hotpatch/hotpatch.h"
#include "slots.h"

#include <algorithm>
#include <atomic>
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

static jvmtiEnv*           g_jvmti  = nullptr;
static hp::VtablePatch     g_doit_patch;
static hp::VtablePatch     g_flush_patch;
static pthread_mutex_t     g_mutex  = PTHREAD_MUTEX_INITIALIZER;

static std::atomic<uint64_t> g_zeroed_arrays{0};
static std::atomic<uint64_t> g_zeroed_bytes{0};

// ─────────────────────────────────────────────────────────────────────────────
// HPROF stream state machine
// ─────────────────────────────────────────────────────────────────────────────

static uint8_t hprof_elem_size(uint8_t t) {
    switch (t) {
        case  4: return 1; // boolean
        case  5: return 2; // char
        case  6: return 4; // float
        case  7: return 8; // double
        case  8: return 1; // byte
        case  9: return 2; // short
        case 10: return 4; // int
        case 11: return 8; // long
        default: return 0;
    }
}

enum class PS : uint8_t {
    FILE_HDR,    // skip HPROF file header: scan for '\0', then skip 12 more bytes
    TOP_TAG,     // expecting top-level record tag byte
    TOP_SKIP9,   // consuming 4 bytes of time_us, then accumulating 4-byte length
    TOP_DATA,    // draining non-heap top-level record body
    SEG_SUB,     // inside HEAP_DUMP_SEGMENT, expecting sub-record tag
    SEG_SKIP,    // draining a fixed-size sub-record body
    INST_FIX,    // consuming first 20 bytes (id8+serial4+classid8) of INSTANCE_DUMP
    INST_LEN,    // accumulating 4-byte fields_len
    INST_BODY,   // skipping fields_len bytes
    OBJ_FIX,     // consuming 12 bytes (id8+serial4) of OBJ_ARRAY_DUMP
    OBJ_CNT,     // accumulating 4-byte count
    OBJ_BODY,    // skipping 8 + count*8 bytes (class_id + elements)
    CLS_FIX,     // consuming 64-byte fixed header of CLASS_DUMP
    CLS_CPLEN,   // accumulating 2-byte constant-pool count
    CLS_CPIDX,   // skipping 2-byte cp entry index
    CLS_CPTYPE,  // reading 1-byte cp entry type
    CLS_CPVAL,   // skipping cp entry value (esz bytes)
    CLS_CPNEXT,  // advance cp_left, loop back to CLS_CPIDX or transition to CLS_SFLEN
    CLS_SFLEN,   // accumulating 2-byte static field count
    CLS_SFNAME,  // skipping 8-byte static field name_id
    CLS_SFTYPE,  // reading 1-byte static field type
    CLS_SFVAL,   // skipping static field value (esz bytes)
    CLS_SFNEXT,  // advance sf_left, loop back to CLS_SFNAME or transition to CLS_IFLEN
    CLS_IFLEN,   // accumulating 2-byte instance field count
    CLS_IFSKIP,  // skipping instance field descriptors (9 bytes each)
    PA_HDR,      // accumulating 17-byte PRIM_ARRAY_DUMP header
    PA_ELEMS,    // element data being zeroed and passed through
};

struct HprofState {
    PS       state      = PS::FILE_HDR;
    uint32_t counter    = 0;   // bytes to drain in current skip/body state
    uint32_t top_rem    = 0;   // remaining bytes in current HEAP_DUMP_SEGMENT
    uint32_t accum      = 0;   // big-endian accumulator (up to 4 bytes)
    int      acc_n      = 0;   // bytes still to read into accum
    uint8_t  hdr[17]    = {};  // PA_HDR accumulator
    int      hdr_pos    = 0;
    int      cp_left    = 0;   // constant-pool entries remaining
    int      sf_left    = 0;   // static field entries remaining
    uint8_t  cp_type    = 0;   // current cp entry type
    uint8_t  sf_type    = 0;   // current static field type
};

// Per-DumpWriter state: each DumpWriter has its own sequential HPROF stream.
struct DwState {
    void*      dw  = nullptr;
    HprofState hs  = {};
};
static DwState g_dw_states[8];

static HprofState& get_dw_state(void* dw, uint8_t first_byte) {
    for (int i = 0; i < 8; i++) {
        if (g_dw_states[i].dw == dw) return g_dw_states[i].hs;
        if (g_dw_states[i].dw == nullptr) {
            g_dw_states[i].dw = dw;
            g_dw_states[i].hs = HprofState{};
            // Worker DumpWriters write HPROF segments directly (no file header).
            if (first_byte != 0x4a) {
                g_dw_states[i].hs.state = PS::TOP_TAG;
            }
            return g_dw_states[i].hs;
        }
    }
    return g_dw_states[0].hs;
}

static void reset_dw_states() {
    for (int i = 0; i < 8; i++) {
        g_dw_states[i].dw  = nullptr;
        g_dw_states[i].hs  = HprofState{};
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Redaction marker (tag 0xDE, body "HPROF-REDACT\x01\x00")
// Layout matches hprof-analyzer's hprof-redact tool:
//   [u1 tag=0xDE][u4 timestamp=0][u4 length=14][14 bytes body]
//
// Injection strategy: after the dump completes, splice the 23-byte marker
// into the output file at offset HPROF_FILE_HDR_LEN (right after the 31-byte
// HPROF file header) using pread/pwrite in reverse-order blocks.
// gz files are skipped — bytes cannot be inserted mid-gzip stream.
// ─────────────────────────────────────────────────────────────────────────────

static const uint8_t MARKER_RECORD[] = {
    0xDE,                                           // tag
    0x00, 0x00, 0x00, 0x00,                        // timestamp
    0x00, 0x00, 0x00, 0x0E,                        // length = 14
    'H','P','R','O','F','-','R','E','D','A','C','T', // "HPROF-REDACT"
    0x01,                                           // mode: 0x01 = lean (arrays only)
    0x00                                            // reserved
};
static constexpr size_t MARKER_LEN        = sizeof(MARKER_RECORD); // 23 bytes
static constexpr size_t HPROF_FILE_HDR_LEN = 31;

// Splice MARKER_RECORD into a plain (uncompressed) HPROF file at HPROF_FILE_HDR_LEN.
// Reads content in 64 KiB blocks back-to-front, shifting each block 23 bytes forward,
// then writes the marker.  Does nothing for .gz files.
static void splice_marker_into_file(const char* path) {
    if (!path || !*path) return;
    size_t plen = strlen(path);
    // Skip gz/zip compressed files — cannot insert bytes mid-stream
    if (plen >= 3 && strcmp(path + plen - 3, ".gz")  == 0) return;
    if (plen >= 4 && strcmp(path + plen - 4, ".zip") == 0) return;

    int fd = open(path, O_RDWR);
    if (fd < 0) {
        HP_ERR("heap-dumper-sanitizer: failed to open %s for marker splice", path);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < (off_t)(HPROF_FILE_HDR_LEN + 1)) {
        close(fd); return;
    }
    off_t orig_size = st.st_size;

    // Extend the file by MARKER_LEN bytes to make room
    if (ftruncate(fd, orig_size + (off_t)MARKER_LEN) < 0) {
        close(fd); return;
    }

    // Shift file content [HPROF_FILE_HDR_LEN .. orig_size) forward by MARKER_LEN
    static const size_t BLK = 65536;
    uint8_t* tmp = (uint8_t*)malloc(BLK);
    if (!tmp) { close(fd); return; }

    off_t src = orig_size;
    bool ok = true;
    while (src > (off_t)HPROF_FILE_HDR_LEN && ok) {
        off_t start = src - (off_t)BLK;
        if (start < (off_t)HPROF_FILE_HDR_LEN) start = (off_t)HPROF_FILE_HDR_LEN;
        size_t sz = (size_t)(src - start);
        ok = (pread(fd,  tmp, sz, start)                   == (ssize_t)sz) &&
             (pwrite(fd, tmp, sz, start + (off_t)MARKER_LEN) == (ssize_t)sz);
        src = start;
    }
    free(tmp);

    if (ok) pwrite(fd, MARKER_RECORD, MARKER_LEN, (off_t)HPROF_FILE_HDR_LEN);
    close(fd);
    if (ok) HP_INFO("heap-dumper-sanitizer: injected 0xDE redact marker into %s", path);
}

// Captured from the metadata DumpWriter's FileWriter on first flush.
// DumpWriter._writer (FileWriter*) = [dw+0x28]; FileWriter._path (const char*) = [fw+0x08].
static char g_dump_path[4096] = {};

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
    // DumpWriter struct offsets (SapMachine 25 aarch64):
    //   +0x08 _buf: buffer base
    //   +0x18 _pos: bytes in buffer
    char*   buf     = *(char**)  ((char*)self + 0x08);
    size_t* pos_ptr = (size_t*)  ((char*)self + 0x18);
    size_t  len     = *pos_ptr;

    if (!buf || len == 0) {
        g_orig_flush(self);
        return;
    }

    pthread_mutex_lock(&g_mutex);
    HprofState& s = get_dw_state(self, (uint8_t)buf[0]);

    // Capture the output path from the metadata DumpWriter on its first flush
    capture_dump_path_if_metadata(self, (uint8_t)buf[0]);

    // ── HPROF stream state machine ────────────────────────────────────────────
    uint8_t* p   = (uint8_t*)buf;
    uint8_t* end = p + len;

    while (p < end) {
        switch (s.state) {

        // ── File header skip ──────────────────────────────────────────────────
        // HPROF file starts with: [version-string '\0'][u4 id_size][u8 timestamp]
        case PS::FILE_HDR: {
            if (s.counter == 0) {
                while (p < end && *p != 0) p++;
                if (p < end) { p++; s.counter = 12; }
            } else {
                size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
                p += eat; s.counter -= (uint32_t)eat;
                if (s.counter == 0) s.state = PS::TOP_TAG;
            }
            break;
        }

        // ── Top-level record parsing ──────────────────────────────────────────

        case PS::TOP_TAG: {
            uint8_t tag = *p++;
            s.accum   = tag;
            s.acc_n   = 4;      // will accumulate 4-byte length next
            s.top_rem = 0;
            s.counter = 4;      // 4 bytes of time_us to drain first
            s.state   = PS::TOP_SKIP9;
            break;
        }

        case PS::TOP_SKIP9: {
            // Phase 1: drain 4 bytes of time_us
            if (s.counter > 0) {
                size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
                p += eat; s.counter -= (uint32_t)eat;
            }
            // Phase 2: accumulate 4-byte big-endian body length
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
                    s.state   = PS::TOP_DATA;
                } else {
                    s.state = PS::TOP_TAG;
                }
            }
            break;
        }

        case PS::TOP_DATA: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::TOP_TAG;
            break;
        }

        // ── HEAP_DUMP_SEGMENT sub-record dispatch ─────────────────────────────

        case PS::SEG_SUB: {
            if (s.top_rem == 0) { s.state = PS::TOP_TAG; break; }
            uint8_t sub = *p++; s.top_rem--;
            // ROOT_* body sizes (tags 0x01–0x09, id_size=8):
            //   0x01 JNI_GLOBAL:    id(8)+ref_id(8)           = 16
            //   0x02 JNI_LOCAL:     id(8)+serial(4)+frame(4)  = 16
            //   0x03 JAVA_FRAME:    id(8)+serial(4)+frame(4)  = 16
            //   0x04 NATIVE_STACK:  id(8)+serial(4)           = 12
            //   0x05 STICKY_CLASS:  id(8)                     =  8
            //   0x06 THREAD_BLOCK:  id(8)+serial(4)           = 12
            //   0x07 MONITOR_USED:  id(8)                     =  8
            //   0x08 THREAD_OBJ:    id(8)+serial(4)+serial(4) = 16
            //   0x09 (not used)                               = 16
            static const uint8_t root_sizes[10] = {0, 16, 16, 16, 12, 8, 12, 8, 16, 16};
            if (sub >= 0x01 && sub <= 0x09) {
                uint32_t sz = root_sizes[sub];
                sz = std::min(sz, s.top_rem);
                s.top_rem -= sz;
                s.counter  = sz;
                s.state    = sz > 0 ? PS::SEG_SKIP : PS::SEG_SUB;
            } else switch (sub) {
                case 0x20: { // CLASS_DUMP — 64-byte fixed header
                    uint32_t sz = std::min(64u, s.top_rem);
                    s.top_rem -= sz;
                    s.counter  = sz;
                    s.acc_n    = 2; s.accum = 0;
                    s.state    = sz > 0 ? PS::CLS_FIX : PS::CLS_CPLEN;
                    break;
                }
                case 0x21: { // INSTANCE_DUMP — id(8)+serial(4)+class_id(8) = 20 bytes fixed
                    uint32_t sz = std::min(20u, s.top_rem);
                    s.top_rem -= sz;
                    s.counter  = sz;
                    s.acc_n    = 4; s.accum = 0;
                    s.state    = sz > 0 ? PS::INST_FIX : PS::INST_LEN;
                    break;
                }
                case 0x22: { // OBJ_ARRAY_DUMP — id(8)+serial(4) = 12 bytes fixed
                    uint32_t sz = std::min(12u, s.top_rem);
                    s.top_rem -= sz;
                    s.counter  = sz;
                    s.acc_n    = 4; s.accum = 0;
                    s.state    = sz > 0 ? PS::OBJ_FIX : PS::OBJ_CNT;
                    break;
                }
                case 0x23: // PRIM_ARRAY_DUMP
                    s.state   = PS::PA_HDR;
                    s.hdr_pos = 0;
                    break;
                default:
                    // Unknown sub-record tag: abandon segment tracking, drain the rest
                    s.counter = s.top_rem;
                    s.top_rem = 0;
                    s.state   = s.counter > 0 ? PS::TOP_DATA : PS::TOP_TAG;
                    break;
            }
            break;
        }

        case PS::SEG_SKIP: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        // ── INSTANCE_DUMP ─────────────────────────────────────────────────────

        case PS::INST_FIX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) { s.acc_n = 4; s.accum = 0; s.state = PS::INST_LEN; }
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
                s.counter  = body;
                s.state    = body > 0 ? PS::INST_BODY : PS::SEG_SUB;
            }
            break;
        }
        case PS::INST_BODY: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        // ── OBJ_ARRAY_DUMP ────────────────────────────────────────────────────

        case PS::OBJ_FIX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) { s.acc_n = 4; s.accum = 0; s.state = PS::OBJ_CNT; }
            break;
        }
        case PS::OBJ_CNT: {
            while (p < end && s.acc_n > 0) {
                s.accum = (s.accum << 8) | *p++;
                s.acc_n--;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.acc_n == 0) {
                // class_id (8 bytes) + count * 8 bytes for element IDs
                uint64_t body64 = 8ULL + (uint64_t)s.accum * 8;
                uint32_t body = (body64 > s.top_rem) ? s.top_rem
                              : (body64 > 0xFFFFFFFFU) ? 0xFFFFFFFFU
                              : (uint32_t)body64;
                s.top_rem -= body;
                s.counter  = body;
                s.state    = body > 0 ? PS::OBJ_BODY : PS::SEG_SUB;
            }
            break;
        }
        case PS::OBJ_BODY: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        // ── CLASS_DUMP ────────────────────────────────────────────────────────
        // Fixed 64-byte header, then:
        //   u2 cp_count × [u2 index][u1 type][value(esz)]
        //   u2 sf_count × [u8 name_id][u1 type][value(esz)]
        //   u2 if_count × [u8 name_id][u1 type]  (9 bytes each, no value)

        case PS::CLS_FIX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) { s.acc_n = 2; s.accum = 0; s.state = PS::CLS_CPLEN; }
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
                    // Start reading cp entry: first skip 2-byte index
                    s.counter = std::min(2u, s.top_rem);
                    s.top_rem -= s.counter;
                    s.state = s.counter > 0 ? PS::CLS_CPIDX : PS::CLS_CPTYPE;
                } else {
                    s.acc_n = 2; s.accum = 0; s.state = PS::CLS_SFLEN;
                }
            }
            break;
        }
        case PS::CLS_CPIDX: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::CLS_CPTYPE;
            break;
        }
        case PS::CLS_CPTYPE: {
            if (p < end) {
                s.cp_type = *p++;
                if (s.top_rem > 0) s.top_rem--;
                uint8_t esz = hprof_elem_size(s.cp_type);
                if (esz == 0) esz = 8; // reference
                s.counter = std::min((uint32_t)esz, s.top_rem);
                s.top_rem -= s.counter;
                s.state = s.counter > 0 ? PS::CLS_CPVAL : PS::CLS_CPNEXT;
            }
            break;
        }
        case PS::CLS_CPVAL: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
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
                s.acc_n = 2; s.accum = 0; s.state = PS::CLS_SFLEN;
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
                    // Start reading sf entry: first skip 8-byte name_id
                    s.counter = std::min(8u, s.top_rem);
                    s.top_rem -= s.counter;
                    s.state = s.counter > 0 ? PS::CLS_SFNAME : PS::CLS_SFTYPE;
                } else {
                    s.acc_n = 2; s.accum = 0; s.state = PS::CLS_IFLEN;
                }
            }
            break;
        }
        case PS::CLS_SFNAME: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::CLS_SFTYPE;
            break;
        }
        case PS::CLS_SFTYPE: {
            if (p < end) {
                s.sf_type = *p++;
                if (s.top_rem > 0) s.top_rem--;
                uint8_t esz = hprof_elem_size(s.sf_type);
                if (esz == 0) esz = 8; // reference
                s.counter = std::min((uint32_t)esz, s.top_rem);
                s.top_rem -= s.counter;
                s.state = s.counter > 0 ? PS::CLS_SFVAL : PS::CLS_SFNEXT;
            }
            break;
        }
        case PS::CLS_SFVAL: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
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
                s.acc_n = 2; s.accum = 0; s.state = PS::CLS_IFLEN;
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
                // Each if descriptor is name_id(8) + type(1) = 9 bytes
                uint64_t total64 = (uint64_t)s.accum * 9;
                uint32_t total = (total64 > s.top_rem) ? s.top_rem
                               : (total64 > 0xFFFFFFFFU) ? 0xFFFFFFFFU
                               : (uint32_t)total64;
                s.top_rem -= total;
                s.counter  = total;
                s.state    = total > 0 ? PS::CLS_IFSKIP : PS::SEG_SUB;
            }
            break;
        }
        case PS::CLS_IFSKIP: {
            size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
            p += eat; s.counter -= (uint32_t)eat;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        // ── PRIM_ARRAY_DUMP ───────────────────────────────────────────────────
        // Header: [u8 id][u4 serial][u4 count][u1 etype] = 17 bytes
        // Element data: count * esz bytes  → zeroed

        case PS::PA_HDR: {
            while (p < end && s.hdr_pos < 17) {
                s.hdr[s.hdr_pos++] = *p++;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.hdr_pos == 17) {
                uint32_t count = ((uint32_t)s.hdr[12] << 24) |
                                 ((uint32_t)s.hdr[13] << 16) |
                                 ((uint32_t)s.hdr[14] <<  8) |
                                  (uint32_t)s.hdr[15];
                uint8_t  etype = s.hdr[16];
                uint8_t  esz   = hprof_elem_size(etype);
                uint64_t total64 = (uint64_t)count * esz;
                uint32_t total = (total64 > s.top_rem) ? s.top_rem
                               : (total64 > 0xFFFFFFFFU) ? 0xFFFFFFFFU
                               : (uint32_t)total64;
                s.top_rem -= total;
                s.counter  = total;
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
            p += eat; s.counter -= (uint32_t)eat;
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

static void JNICALL replacement_doit(void* vmhd) {
    reset_dw_states();
    g_zeroed_arrays.store(0, std::memory_order_relaxed);
    g_zeroed_bytes.store(0, std::memory_order_relaxed);
    g_dump_path[0] = '\0';

    // Patch DumpWriter::flush (slot 3 of shared __ZTV10DumpWriter vtable).
    // Affects all DumpWriter instances for this dump; sees raw HPROF bytes
    // regardless of whether gz compression is active.
    bool patched = g_flush_patch.apply("libjvm", "__ZTV10DumpWriter", 3,
                                       (void*)replacement_flush);
    if (!patched)
        HP_ERR("heap-dumper-sanitizer: VtablePatch on DumpWriter::flush failed");
    else
        g_orig_flush = (flush_fn_t)g_flush_patch.orig_fn;

    if (g_orig_doit) g_orig_doit(vmhd);

    if (patched) {
        g_flush_patch.revert();
        g_orig_flush = nullptr;
        HP_INFO("heap-dumper-sanitizer: zeroed %llu prim arrays, %llu bytes",
                (unsigned long long)g_zeroed_arrays.load(std::memory_order_relaxed),
                (unsigned long long)g_zeroed_bytes.load(std::memory_order_relaxed));
        // Splice the 0xDE redact marker into the output file (plain dumps only)
        splice_marker_into_file(g_dump_path);
    }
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

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("zeroedArrays"), const_cast<char*>("()J"), (void*)n_zeroed_arrays },
    { const_cast<char*>("zeroedBytes"),  const_cast<char*>("()J"), (void*)n_zeroed_bytes  },
};

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* env, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    env->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_doit_patch.revert();
    HP_INFO("heap-dumper-sanitizer: reverted on VMDeath");
}

// ─────────────────────────────────────────────────────────────────────────────
// Agent entry point
// ─────────────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("heap-dumper-sanitizer: GetEnv(JVMTI) failed");
        return JNI_ERR;
    }
    g_jvmti = jvmti;

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath      = on_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_doit_patch.apply(hp::slots::VM_HEAP_DUMPER_DOIT, (void*)replacement_doit)) {
        HP_ERR("heap-dumper-sanitizer: VtablePatch of VM_HeapDumper::doit failed");
        return JNI_ERR;
    }
    g_orig_doit = (doit_fn_t)g_doit_patch.orig_fn;

    HP_INFO("heap-dumper-sanitizer: patched VM_HeapDumper::doit — HPROF prim-array stream sanitizer active");
    return JNI_OK;
}
