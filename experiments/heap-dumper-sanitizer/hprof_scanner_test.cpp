// hprof_scanner_test.cpp — standalone unit test for hprof_scanner.h (no JVM).
//
// Builds a synthetic HPROF stream containing every record shape the scanner
// must walk (file header, UTF8, LOAD_CLASS, GC roots, CLASS_DUMP with
// constant pool / statics / instance fields, INSTANCE_DUMP, OBJ_ARRAY_DUMP,
// PRIM_ARRAY_DUMP of all eight element types, HEAP_DUMP_END), then feeds it
// to hprof::scan() split into slices of every size from 1 byte up — the way
// DumpWriter::flush hands buffers over — with a sink that zeroes element
// bytes.  The result must equal the input with exactly the prim-array
// element bytes zeroed, independent of where the slices were cut.
//
// Build + run: make -C experiments/heap-dumper-sanitizer unit-test
#include "hprof_scanner.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

using Bytes = std::vector<uint8_t>;

static int g_failures = 0;
#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                   \
            fprintf(stderr, __VA_ARGS__);                                                          \
            fprintf(stderr, "\n");                                                                 \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

struct Writer {
    Bytes out;
    Bytes secret_mask; // 1 where a byte is prim-array element data
    void u1(uint8_t v, bool secret = false) {
        out.push_back(v);
        secret_mask.push_back(secret);
    }
    void u2(uint32_t v) {
        u1(v >> 8);
        u1(v);
    }
    void u4(uint32_t v) {
        u2(v >> 16);
        u2(v);
    }
    void id(uint64_t v) {
        u4(v >> 32);
        u4((uint32_t)v);
    }
    void raw(const char* s, size_t n) {
        for (size_t i = 0; i < n; i++)
            u1((uint8_t)s[i]);
    }
};

// Patch a u4 big-endian length written earlier at `at`.
static void put_u4(Bytes& b, size_t at, uint32_t v) {
    b[at] = v >> 24;
    b[at + 1] = v >> 16;
    b[at + 2] = v >> 8;
    b[at + 3] = v;
}

static size_t begin_record(Writer& w, uint8_t tag) {
    w.u1(tag);
    w.u4(0); // time
    size_t len_at = w.out.size();
    w.u4(0); // length, patched by end_record
    return len_at;
}
static void end_record(Writer& w, size_t len_at) {
    put_u4(w.out, len_at, (uint32_t)(w.out.size() - len_at - 4));
}

static void prim_array(Writer& w, uint8_t type, uint32_t count, uint8_t fill) {
    w.u1(hprof::SUB_PRIM_ARRAY_DUMP);
    w.id(0x1000 + type);
    w.u4(7);
    w.u4(count);
    w.u1(type);
    for (uint32_t i = 0; i < count * hprof::elem_size(type); i++)
        w.u1((uint8_t)(fill + i), true);
}

static Writer build_stream(bool with_header) {
    Writer w;
    if (with_header) {
        w.raw("JAVA PROFILE 1.0.2", 19); // includes '\0'
        w.u4(8);
        w.id(0x0123456789ABCDEFull);
        size_t r = begin_record(w, 0x01); // UTF8
        w.id(1);
        w.raw("secret-looking-name", 19);
        end_record(w, r);
        r = begin_record(w, 0x02); // LOAD_CLASS
        w.u4(1);
        w.id(0x500);
        w.u4(0);
        w.id(1);
        end_record(w, r);
    }
    size_t seg = begin_record(w, hprof::TAG_HEAP_DUMP_SEGMENT);
    // GC roots
    w.u1(0x01); // JNI_GLOBAL: id, id
    w.id(0x10);
    w.id(0x11);
    w.u1(0x08); // THREAD_OBJ: id, u4, u4
    w.id(0x12);
    w.u4(1);
    w.u4(2);
    w.u1(0xFF); // ROOT_UNKNOWN: id
    w.id(0x13);
    w.u1(0x05); // STICKY_CLASS: id
    w.id(0x500);
    // CLASS_DUMP with 2 cp entries, 3 statics, 2 instance fields
    w.u1(hprof::SUB_CLASS_DUMP);
    w.id(0x500);
    w.u4(0);
    for (int i = 0; i < 6; i++)
        w.id(0); // super, loader, signers, pd, reserved x2
    w.u4(16);    // instance size
    w.u2(2);
    w.u2(1), w.u1(10), w.u4(0xCAFEBABE); // cp: int
    w.u2(2), w.u1(2), w.id(0x77);        // cp: object
    w.u2(3);
    w.id(2), w.u1(11), w.id(0x1122334455667788ull); // static long
    w.id(3), w.u1(5), w.u2(0x4142);                 // static char
    w.id(4), w.u1(2), w.id(0x99);                   // static object
    w.u2(2);
    w.id(5), w.u1(10);
    w.id(6), w.u1(2);
    // INSTANCE_DUMP with 12 bytes of fields (scalars are kept)
    w.u1(hprof::SUB_INSTANCE_DUMP);
    w.id(0x600);
    w.u4(0);
    w.id(0x500);
    w.u4(12);
    w.u4(424242);
    w.id(0x601);
    // OBJ_ARRAY_DUMP with 3 elements
    w.u1(hprof::SUB_OBJ_ARRAY_DUMP);
    w.id(0x700);
    w.u4(0);
    w.u4(3);
    w.id(0x500);
    w.id(1), w.id(2), w.id(3);
    // PRIM_ARRAY_DUMP of every element type, including an empty one
    for (uint8_t t = 4; t <= 11; t++)
        prim_array(w, t, 5 + t, (uint8_t)(0x40 + t));
    prim_array(w, 8, 0, 0x55);
    prim_array(w, 8, 3000, 0x31); // spans many small slices
    end_record(w, seg);
    // a second segment that starts right after the first
    seg = begin_record(w, hprof::TAG_HEAP_DUMP_SEGMENT);
    prim_array(w, 5, 4, 0x61);
    end_record(w, seg);
    size_t end = begin_record(w, hprof::TAG_HEAP_DUMP_END);
    end_record(w, end);
    return w;
}

class ZeroSink final : public hprof::PaSink {
  public:
    int arrays = 0;
    void on_pa_begin(hprof::HprofState&) override { arrays++; }
    void on_pa_chunk(hprof::HprofState&, uint8_t* at, size_t n) override { memset(at, 0, n); }
};

static Bytes expected_output(const Writer& w) {
    Bytes e = w.out;
    for (size_t i = 0; i < e.size(); i++)
        if (w.secret_mask[i]) e[i] = 0;
    return e;
}

static void test_all_slice_sizes(bool with_header) {
    const Writer w = build_stream(with_header);
    const Bytes want = expected_output(w);
    for (size_t slice = 1; slice <= w.out.size(); slice += (slice < 64 ? 1 : 97)) {
        Bytes buf = w.out;
        hprof::HprofState st;
        if (!with_header) st.state = hprof::PS::TOP_TAG;
        ZeroSink sink;
        for (size_t off = 0; off < buf.size(); off += slice) {
            size_t n = std::min(slice, buf.size() - off);
            hprof::scan(st, buf.data() + off, buf.data() + off + n, sink);
        }
        CHECK(buf == want, "header=%d slice=%zu: output differs from expectation", with_header,
              slice);
        CHECK(st.end_seen == 1, "header=%d slice=%zu: HEAP_DUMP_END not seen", with_header, slice);
        CHECK(st.state == hprof::PS::TOP_TAG, "header=%d slice=%zu: not at a record boundary",
              with_header, slice);
        CHECK(sink.arrays == 10, "header=%d slice=%zu: %d arrays, want 10", with_header, slice,
              sink.arrays);
        if (buf != want) return; // one report per mode is enough
    }
}

static bool strict_bad(Bytes b, bool anchored_at_header) {
    hprof::HprofState st;
    if (!anchored_at_header) st.state = hprof::PS::TOP_TAG;
    hprof::NullSink sink;
    hprof::scan(st, b.data(), b.data() + b.size(), sink, true);
    return st.bad != 0;
}

static void test_strict_mode() {
    const Writer w = build_stream(true);
    CHECK(!strict_bad(w.out, true), "valid stream flagged bad");
    const Writer worker = build_stream(false);
    CHECK(!strict_bad(worker.out, false), "valid worker stream flagged bad");

    Bytes gzip = {0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03};
    CHECK(strict_bad(gzip, false), "gzip bytes accepted as HPROF");
    Bytes magic = w.out;
    magic[0] = 'X';
    CHECK(strict_bad(magic, true), "wrong file magic accepted");
    Bytes badtype = worker.out;
    // first prim array's type byte: find the 0x23 sub-tag of the first PA
    for (size_t i = 0; i + 17 < badtype.size(); i++) {
        if (badtype[i] == hprof::SUB_PRIM_ARRAY_DUMP && worker.secret_mask[i + 18]) {
            badtype[i + 17] = 3; // not a basic type
            break;
        }
    }
    CHECK(strict_bad(badtype, false), "invalid prim-array element type accepted");
}

// Unknown sub-record: the rest of its segment is zeroed (fail closed), the
// next segment is walked normally.
static void test_unknown_subtag_fails_closed() {
    Writer w;
    size_t seg = begin_record(w, hprof::TAG_HEAP_DUMP_SEGMENT);
    w.u1(0x42); // unknown sub-tag
    w.raw("plaintext-after-unknown-tag", 27);
    end_record(w, seg);
    seg = begin_record(w, hprof::TAG_HEAP_DUMP_SEGMENT);
    prim_array(w, 8, 4, 0x70);
    end_record(w, seg);
    end_record(w, begin_record(w, hprof::TAG_HEAP_DUMP_END));
    Bytes buf = w.out;
    hprof::HprofState st;
    st.state = hprof::PS::TOP_TAG;
    ZeroSink sink;
    hprof::scan(st, buf.data(), buf.data() + buf.size(), sink);
    CHECK(memchr(buf.data(), 'p', buf.size()) == nullptr, "bytes after unknown sub-tag leaked");
    CHECK(sink.arrays == 2, "expected unknown remainder + 1 array, got %d", sink.arrays);
    CHECK(st.end_seen == 1 && st.state == hprof::PS::TOP_TAG, "lost sync after unknown sub-tag");
}

int main() {
    test_all_slice_sizes(true);
    test_all_slice_sizes(false);
    test_strict_mode();
    test_unknown_subtag_fails_closed();
    if (g_failures) {
        fprintf(stderr, "hprof_scanner_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("hprof_scanner_test: OK\n");
    return 0;
}
