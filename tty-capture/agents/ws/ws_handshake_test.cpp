// Unit check for ws_handshake.h (built and run by `make check-ws-handshake`).
#include "agents/ws/ws_handshake.h"

#include <cstdio>
#include <string>

static int g_failures = 0;

static void expect_eq(const std::string& what, const std::string& got, const std::string& want) {
    if (got == want) return;
    std::printf("FAIL: %s: got '%s', want '%s'\n", what.c_str(), got.c_str(), want.c_str());
    ++g_failures;
}

static std::string sha1_hex(const std::string& s) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (const uint8_t b : ws::sha1(s)) {
        out += kHex[b >> 4];
        out += kHex[b & 15];
    }
    return out;
}

int main() {
    // FIPS 180 test vectors, incl. the empty string and a two-block message.
    expect_eq("sha1('')", sha1_hex(""), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    expect_eq("sha1('abc')", sha1_hex("abc"), "a9993e364706816aba3e25717850c26c9cd0d89d");
    expect_eq("sha1(448-bit)", sha1_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "84983e441c3bd26ebaae4aa1f95129e5e54670f1");

    const auto b = [](const char* s) {
        return ws::base64(reinterpret_cast<const uint8_t*>(s), std::strlen(s));
    };
    expect_eq("base64('')", b(""), "");
    expect_eq("base64('f')", b("f"), "Zg==");
    expect_eq("base64('fo')", b("fo"), "Zm8=");
    expect_eq("base64('foobar')", b("foobar"), "Zm9vYmFy");

    // RFC 6455 §1.3 handshake example (cross-checked with Python hashlib).
    expect_eq("accept_key(RFC 6455)", ws::accept_key("dGhlIHNhbXBsZSBub25jZQ=="),
              "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    if (g_failures) return 1;
    std::printf("PASS: ws_handshake\n");
    return 0;
}
