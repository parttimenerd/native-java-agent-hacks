// hprof_scanner.h — incremental, byte-exact HPROF stream walker.
//
// HotSpot's heap dumper emits one sequential HPROF byte stream per DumpWriter
// and hands it to DumpWriter::flush() in ~1 MiB slices that split records at
// arbitrary byte boundaries.  hprof_scan() is a resumable state machine: feed
// it consecutive slices of one stream (with the same HprofState) and it calls
// the PaSink for every PRIM_ARRAY_DUMP element span it walks over, in place,
// so the sink can zero the bytes before they leave the process.
//
// It has no JVM dependencies; hprof_scanner_test.cpp drives it standalone.
//
// HPROF layout (64-bit HotSpot: identifier size is always 8):
//
//   "JAVA PROFILE 1.0.2\0" u4 id_size u8 timestamp      file header (main writer only)
//   u1 tag  u4 time  u4 length  body[length]            top-level record
//
//   HEAP_DUMP (0x0C) / HEAP_DUMP_SEGMENT (0x1C) bodies are a sequence of
//   sub-records, each starting with a u1 sub-tag:
//     0x01..0x09  GC roots                fixed size (kRootSizes)
//     0xFF        ROOT_UNKNOWN            id
//     0x20        CLASS_DUMP              64-byte header, constant pool,
//                                         static fields, instance field descs
//     0x21        INSTANCE_DUMP           id u4 id, u4 n, n bytes of fields
//     0x22        OBJ_ARRAY_DUMP          id u4, u4 count, id, count ids
//     0x23        PRIM_ARRAY_DUMP         id u4, u4 count, u1 type,   (17-byte header)
//                                         count * sizeof(type) bytes  ← sink sees these
//   HEAP_DUMP_END (0x2C) terminates the dump.
//
// Every skip inside a heap segment is clamped to the bytes the segment header
// says remain (top_rem), so a malformed length can never make the walker run
// past the segment.  An unknown sub-record tag makes the rest of its segment
// unparseable; that remainder is handed to the sink as element data, i.e. the
// sanitizer zeroes it (fail closed) rather than letting it through.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hprof {

static constexpr uint32_t kIdSize = 8;

// Top-level record tags the scanner cares about.
static constexpr uint8_t TAG_HEAP_DUMP = 0x0C;
static constexpr uint8_t TAG_HEAP_DUMP_SEGMENT = 0x1C;
static constexpr uint8_t TAG_HEAP_DUMP_END = 0x2C;
// Heap-dump sub-record tags.
static constexpr uint8_t SUB_ROOT_UNKNOWN = 0xFF;
static constexpr uint8_t SUB_CLASS_DUMP = 0x20;
static constexpr uint8_t SUB_INSTANCE_DUMP = 0x21;
static constexpr uint8_t SUB_OBJ_ARRAY_DUMP = 0x22;
static constexpr uint8_t SUB_PRIM_ARRAY_DUMP = 0x23;

static constexpr uint32_t kClassDumpHeader = 7 * kIdSize + 2 * 4;  // 64
static constexpr uint32_t kInstanceHeader = kIdSize + 4 + kIdSize; // id, serial, class id
static constexpr uint32_t kObjArrayHeader = kIdSize + 4;           // id, serial
static constexpr int kPrimArrayHeader = kIdSize + 4 + 4 + 1;       // 17
// GC-root sub-record body sizes, indexed by sub-tag 0x01..0x09.
static constexpr uint8_t kRootSizes[10] = {0, 16, 16, 16, 12, 8, 12, 8, 16, 16};

// Size of an HPROF basic-type value; 0 for unknown / object (2).
inline uint8_t elem_size(uint8_t type) {
    switch (type) {
    case 4: // boolean
    case 8: // byte
        return 1;
    case 5: // char
    case 9: // short
        return 2;
    case 6:  // float
    case 10: // int
        return 4;
    case 7:  // double
    case 11: // long
        return 8;
    default:
        return 0;
    }
}

// Value size of a constant-pool / static-field entry (object refs are ids).
inline uint32_t value_size(uint8_t type) {
    uint8_t esz = elem_size(type);
    return esz ? esz : kIdSize;
}

inline bool is_known_top_tag(uint8_t tag) {
    switch (tag) {
    case 0x01: // UTF8
    case 0x02: // LOAD_CLASS
    case 0x03: // UNLOAD_CLASS
    case 0x04: // FRAME
    case 0x05: // TRACE
    case 0x06: // ALLOC_SITES
    case 0x07: // HEAP_SUMMARY
    case 0x0a: // START_THREAD
    case 0x0b: // END_THREAD
    case 0x0c: // HEAP_DUMP
    case 0x0d: // CPU_SAMPLES
    case 0x0e: // CONTROL_SETTINGS
    case 0x1c: // HEAP_DUMP_SEGMENT
    case 0x2c: // HEAP_DUMP_END (reachable in the first flush of a tiny dump)
        return true;
    default:
        return false;
    }
}

enum class PS : uint8_t {
    FILE_HDR,   // HPROF file header: magic up to '\0', then 12 more bytes
    TOP_TAG,    // expecting a top-level record tag byte
    TOP_HDR,    // skipping the u4 time, then accumulating the u4 length
    TOP_DATA,   // draining a non-heap top-level record body
    SEG_SUB,    // inside a heap segment, expecting a sub-record tag
    SEG_SKIP,   // draining a fixed-size sub-record body
    INST_FIX,   // INSTANCE_DUMP: id + serial + class id
    INST_LEN,   //   u4 field-bytes length
    INST_BODY,  //   field bytes
    OBJ_FIX,    // OBJ_ARRAY_DUMP: id + serial
    OBJ_CNT,    //   u4 element count
    OBJ_BODY,   //   class id + count ids
    CLS_FIX,    // CLASS_DUMP: 64-byte fixed header
    CLS_CPLEN,  //   u2 constant-pool count
    CLS_CPIDX,  //   u2 cp entry index
    CLS_CPTYPE, //   u1 cp entry type
    CLS_CPVAL,  //   cp entry value
    CLS_CPNEXT, //   next cp entry or → static fields
    CLS_SFLEN,  //   u2 static-field count
    CLS_SFNAME, //   static field name id
    CLS_SFTYPE, //   u1 static field type
    CLS_SFVAL,  //   static field value
    CLS_SFNEXT, //   next static field or → instance fields
    CLS_IFLEN,  //   u2 instance-field count
    CLS_IFSKIP, //   instance field descriptors (id + u1 type each)
    PA_HDR,     // PRIM_ARRAY_DUMP: 17-byte header
    PA_ELEMS,   //   element bytes → sink
};

struct HprofState {
    PS state = PS::FILE_HDR;
    uint32_t counter = 0;               // bytes left in the current skip / element span
    uint32_t top_rem = 0;               // bytes left in the current heap segment
    uint32_t accum = 0;                 // big-endian integer being accumulated
    int acc_n = 0;                      // bytes still to read into accum
    uint8_t hdr[kPrimArrayHeader] = {}; // PRIM_ARRAY_DUMP header bytes
    int hdr_pos = 0;                    // PA_HDR fill level (FILE_HDR: "magic checked" flag)
    int cp_left = 0;                    // constant-pool entries remaining
    int sf_left = 0;                    // static fields remaining
    int bad = 0;                        // strict mode: structurally impossible byte seen
    uint8_t end_seen = 0;               // HEAP_DUMP_END record header parsed
    uint8_t is_main = 0;                // stream starts with the file header ('J')
    uint8_t gz_merging = 0;             // agent: gzip member bytes now flow through
    uint8_t pa_counted = 0;             // sink bookkeeping: current array already counted
};

// Receives prim-array element spans.  `at` points into the caller's buffer.
class PaSink {
  public:
    virtual ~PaSink() = default;
    virtual void on_pa_begin(HprofState& s) = 0;
    virtual void on_pa_chunk(HprofState& s, uint8_t* at, size_t n) = 0;
};

class NullSink final : public PaSink {
  public:
    void on_pa_begin(HprofState&) override {}
    void on_pa_chunk(HprofState&, uint8_t*, size_t) override {}
};

namespace detail {

// Consume up to s.counter bytes; true once the counter reaches 0.
inline bool drain(HprofState& s, uint8_t*& p, uint8_t* end) {
    size_t eat = std::min((size_t)(end - p), (size_t)s.counter);
    p += eat;
    s.counter -= (uint32_t)eat;
    return s.counter == 0;
}

// Accumulate s.acc_n big-endian bytes into s.accum (they belong to the
// current segment, so top_rem shrinks too); true once complete.
inline bool accumulate(HprofState& s, uint8_t*& p, uint8_t* end) {
    while (p < end && s.acc_n > 0) {
        s.accum = (s.accum << 8) | *p++;
        s.acc_n--;
        if (s.top_rem > 0) s.top_rem--;
    }
    return s.acc_n == 0;
}

inline void start_accum(HprofState& s, int nbytes, PS next) {
    s.acc_n = nbytes;
    s.accum = 0;
    s.state = next;
}

// Reserve `n` bytes of the current segment for a skip (clamped to what the
// segment has left) and return the clamped count.
inline uint32_t take(HprofState& s, uint64_t n) {
    uint32_t t = n > s.top_rem ? s.top_rem : (uint32_t)n;
    s.top_rem -= t;
    return t;
}

// Fixed-size skip of `n` segment bytes, then `then`; `empty` if nothing left.
inline void skip_then(HprofState& s, uint64_t n, PS skip_state, PS empty) {
    s.counter = take(s, n);
    s.state = s.counter > 0 ? skip_state : empty;
}

} // namespace detail

// Walk [p, end) of one stream.  With strict=true the walker flags (s.bad)
// bytes no real HotSpot stream can contain — a wrong file-header magic, an
// unknown top-level tag, a bad prim-array element type, an unknown sub-tag.
// The agent's layout discovery uses this to tell the real HPROF buffer of a
// DumpWriter apart from other large buffers; the hot path runs lenient.
inline void scan(HprofState& s, uint8_t* p, uint8_t* end, PaSink& sink, bool strict = false) {
    using namespace detail;
    while (p < end) {
        switch (s.state) {

        case PS::FILE_HDR:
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
                    s.counter = 12; // u4 id_size + u8 timestamp
                }
            } else if (drain(s, p, end)) {
                s.state = PS::TOP_TAG;
            }
            break;

        case PS::TOP_TAG: {
            uint8_t tag = *p++;
            if (strict && !is_known_top_tag(tag)) s.bad = 1;
            s.accum = tag; // remembered until the length is known
            s.acc_n = 4;
            s.top_rem = 0; // doubles as the length accumulator
            s.counter = 4; // u4 time
            s.state = PS::TOP_HDR;
            break;
        }

        case PS::TOP_HDR:
            if (s.counter > 0) drain(s, p, end);
            while (s.counter == 0 && s.acc_n > 0 && p < end) {
                s.top_rem = (s.top_rem << 8) | *p++;
                s.acc_n--;
            }
            if (s.counter == 0 && s.acc_n == 0) {
                const uint8_t tag = (uint8_t)s.accum;
                if (tag == TAG_HEAP_DUMP_END) s.end_seen = 1;
                const bool is_heap = tag == TAG_HEAP_DUMP_SEGMENT || tag == TAG_HEAP_DUMP;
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

        case PS::TOP_DATA:
            if (drain(s, p, end)) s.state = PS::TOP_TAG;
            break;

        case PS::SEG_SUB: {
            if (s.top_rem == 0) {
                s.state = PS::TOP_TAG;
                break;
            }
            const uint8_t sub = *p++;
            s.top_rem--;
            if (sub >= 0x01 && sub <= 0x09) {
                skip_then(s, kRootSizes[sub], PS::SEG_SKIP, PS::SEG_SUB);
            } else if (sub == SUB_ROOT_UNKNOWN) {
                skip_then(s, kIdSize, PS::SEG_SKIP, PS::SEG_SUB);
            } else if (sub == SUB_CLASS_DUMP) {
                start_accum(s, 2, PS::CLS_CPLEN);
                skip_then(s, kClassDumpHeader, PS::CLS_FIX, PS::CLS_CPLEN);
            } else if (sub == SUB_INSTANCE_DUMP) {
                start_accum(s, 4, PS::INST_LEN);
                skip_then(s, kInstanceHeader, PS::INST_FIX, PS::INST_LEN);
            } else if (sub == SUB_OBJ_ARRAY_DUMP) {
                start_accum(s, 4, PS::OBJ_CNT);
                skip_then(s, kObjArrayHeader, PS::OBJ_FIX, PS::OBJ_CNT);
            } else if (sub == SUB_PRIM_ARRAY_DUMP) {
                s.state = PS::PA_HDR;
                s.hdr_pos = 0;
            } else {
                // Unknown sub-record: the rest of this segment cannot be
                // walked.  Fail closed — hand it to the sink as element data.
                if (strict) s.bad = 1;
                s.counter = s.top_rem;
                s.top_rem = 0;
                if (s.counter > 0) {
                    sink.on_pa_begin(s);
                    s.state = PS::PA_ELEMS;
                } else {
                    s.state = PS::TOP_TAG;
                }
            }
            break;
        }

        case PS::SEG_SKIP:
            if (drain(s, p, end)) s.state = PS::SEG_SUB;
            break;

        case PS::INST_FIX:
            if (drain(s, p, end)) start_accum(s, 4, PS::INST_LEN);
            break;
        case PS::INST_LEN:
            if (accumulate(s, p, end)) skip_then(s, s.accum, PS::INST_BODY, PS::SEG_SUB);
            break;
        case PS::INST_BODY:
            if (drain(s, p, end)) s.state = PS::SEG_SUB;
            break;

        case PS::OBJ_FIX:
            if (drain(s, p, end)) start_accum(s, 4, PS::OBJ_CNT);
            break;
        case PS::OBJ_CNT:
            if (accumulate(s, p, end))
                skip_then(s, kIdSize + (uint64_t)s.accum * kIdSize, PS::OBJ_BODY, PS::SEG_SUB);
            break;
        case PS::OBJ_BODY:
            if (drain(s, p, end)) s.state = PS::SEG_SUB;
            break;

        case PS::CLS_FIX:
            if (drain(s, p, end)) start_accum(s, 2, PS::CLS_CPLEN);
            break;
        case PS::CLS_CPLEN:
            if (accumulate(s, p, end)) {
                s.cp_left = (int)s.accum;
                if (s.cp_left > 0)
                    skip_then(s, 2, PS::CLS_CPIDX, PS::CLS_CPTYPE);
                else
                    start_accum(s, 2, PS::CLS_SFLEN);
            }
            break;
        case PS::CLS_CPIDX:
            if (drain(s, p, end)) s.state = PS::CLS_CPTYPE;
            break;
        case PS::CLS_CPTYPE: {
            const uint8_t type = *p++;
            if (s.top_rem > 0) s.top_rem--;
            skip_then(s, value_size(type), PS::CLS_CPVAL, PS::CLS_CPNEXT);
            break;
        }
        case PS::CLS_CPVAL:
            if (drain(s, p, end)) s.state = PS::CLS_CPNEXT;
            break;
        case PS::CLS_CPNEXT:
            if (--s.cp_left > 0)
                skip_then(s, 2, PS::CLS_CPIDX, PS::CLS_CPTYPE);
            else
                start_accum(s, 2, PS::CLS_SFLEN);
            break;
        case PS::CLS_SFLEN:
            if (accumulate(s, p, end)) {
                s.sf_left = (int)s.accum;
                if (s.sf_left > 0)
                    skip_then(s, kIdSize, PS::CLS_SFNAME, PS::CLS_SFTYPE);
                else
                    start_accum(s, 2, PS::CLS_IFLEN);
            }
            break;
        case PS::CLS_SFNAME:
            if (drain(s, p, end)) s.state = PS::CLS_SFTYPE;
            break;
        case PS::CLS_SFTYPE: {
            const uint8_t type = *p++;
            if (s.top_rem > 0) s.top_rem--;
            skip_then(s, value_size(type), PS::CLS_SFVAL, PS::CLS_SFNEXT);
            break;
        }
        case PS::CLS_SFVAL:
            if (drain(s, p, end)) s.state = PS::CLS_SFNEXT;
            break;
        case PS::CLS_SFNEXT:
            if (--s.sf_left > 0)
                skip_then(s, kIdSize, PS::CLS_SFNAME, PS::CLS_SFTYPE);
            else
                start_accum(s, 2, PS::CLS_IFLEN);
            break;
        case PS::CLS_IFLEN:
            if (accumulate(s, p, end))
                skip_then(s, (uint64_t)s.accum * (kIdSize + 1), PS::CLS_IFSKIP, PS::SEG_SUB);
            break;
        case PS::CLS_IFSKIP:
            if (drain(s, p, end)) s.state = PS::SEG_SUB;
            break;

        case PS::PA_HDR:
            while (p < end && s.hdr_pos < kPrimArrayHeader) {
                s.hdr[s.hdr_pos++] = *p++;
                if (s.top_rem > 0) s.top_rem--;
            }
            if (s.hdr_pos == kPrimArrayHeader) {
                const uint32_t count = ((uint32_t)s.hdr[12] << 24) | ((uint32_t)s.hdr[13] << 16) |
                                       ((uint32_t)s.hdr[14] << 8) | (uint32_t)s.hdr[15];
                const uint8_t etype = s.hdr[16];
                const uint8_t esz = elem_size(etype);
                if (strict && esz == 0) s.bad = 1;
                s.counter = take(s, (uint64_t)count * esz);
                if (s.counter > 0) {
                    sink.on_pa_begin(s);
                    s.state = PS::PA_ELEMS;
                } else {
                    s.state = PS::SEG_SUB;
                }
            }
            break;

        case PS::PA_ELEMS: {
            size_t n = std::min((size_t)(end - p), (size_t)s.counter);
            sink.on_pa_chunk(s, p, n);
            p += n;
            s.counter -= (uint32_t)n;
            if (s.counter == 0) s.state = PS::SEG_SUB;
            break;
        }

        } // switch
    } // while
}

} // namespace hprof
