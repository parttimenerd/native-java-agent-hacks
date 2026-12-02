/*
 * tty_ws: JVMTI agent that intercepts every string the JVM writes through its
 * internal `tty` stream (defaultStream) and streams each line live to a
 * browser over WebSocket.  A gzip backup log is also written on VMDeath,
 * sharing the same LogBuffer infrastructure as tty_compressor.
 *
 * Architecture:
 *   hooked_write  →  LogBuffer (gz backup)
 *                 →  line_feed  →  ring buffer  →  pump thread  →  ws_broadcast
 *
 *   A separate server thread accepts HTTP/WebSocket connections.
 *   The pump thread drains the ring buffer every 20 ms so that ws_broadcast
 *   (frame building + send(2)) never stalls the JVM tty hot path.
 *
 * Self-contained: no external libraries beyond zlib and macOS CommonCrypto
 * (SHA-1 for WebSocket handshake, both ship with macOS).
 *
 * Options (comma-separated, via -agentpath:...=<options>):
 *
 *   logdir=<path>           write a timestamped .gz backup into this directory
 *   path=<path>             if path ends in .gz use it directly; otherwise a dir
 *   file=<path>             alias for path=
 *   port=<n>                HTTP/WS listen port (default 7655; 1–65535)
 *   verbose                 print agent lifecycle messages to stderr
 *   skip_original_write     capture without forwarding to the original write
 *   soft_install            continue loading even if the vtable hook fails
 *
 * Startup fails (JNI_ERR) on unknown or malformed options.
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "agents/common/agent_common.h"

#include <jvmti.h>
#include <jni.h>
#include <zlib.h>

#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h> // SHA-1, ships with macOS
#else
#include <openssl/sha.h> // SHA-1 on Linux
#endif

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// ── Agent identity ─────────────────────────────────────────────────────────────

static constexpr std::string_view kAgent = "tty-ws";

#define ERR(...) tty_agents::log_error(kAgent, __VA_ARGS__)
#define INFO(v, ...) tty_agents::log_info((v), kAgent, __VA_ARGS__)

// ── Configuration ─────────────────────────────────────────────────────────────

using WriteFn = void (*)(void*, const char*, size_t);
using XlogWriteFn = void (*)(void*, const void*, const char*);

struct Config {
    std::filesystem::path path{"."};
    bool path_is_file = false;
    int port = 7655;
    bool verbose = false;
    bool skip_original_write = false;
    bool soft_install = false;
    bool capture_ul = false;
};

static Config g_config;

// ── Global state ──────────────────────────────────────────────────────────────

static tty_agents::LogBuffer<> g_log;
static tty_agents::Stats g_stats;
static hp::InstanceVtablePatch g_patch;
static std::atomic<WriteFn> g_orig_write = nullptr;
static std::atomic_bool g_uninstalled = false;

static XlogWriteFn g_orig_xlog_stdout = nullptr;
static XlogWriteFn g_orig_xlog_stderr = nullptr;
static hp::VtablePatch<XlogWriteFn> g_patch_stdout;
static hp::VtablePatch<XlogWriteFn> g_patch_stderr;

// ── WebSocket server state ────────────────────────────────────────────────────

static std::mutex g_ws_mutex;
static std::vector<int> g_ws_clients;
static int g_server_fd = -1;
static pthread_t g_server_thread = 0;
static std::atomic_bool g_server_running = false;

// ── Line ring buffer (pump thread side) ───────────────────────────────────────
// hooked_write assembles incoming bytes into lines in fixed buffers (rule 8:
// no allocation on the tty hot path).  Complete lines go into a ring; the pump
// thread drains the ring and calls ws_broadcast() off the hot path.

static constexpr size_t kPendingCap = 8192;
static constexpr size_t kLineCap = 1024;
static constexpr size_t kRingLines = 512;
static constexpr size_t kPumpBatch = 32;

static char g_pending[kPendingCap];
static size_t g_pending_len = 0;
static char g_ring[kRingLines][kLineCap];
static size_t g_ring_lens[kRingLines];
static size_t g_ring_r = 0, g_ring_w = 0;

static std::atomic<uint64_t> g_dropped_lines{0};
static std::mutex g_line_mutex;
static std::atomic_bool g_pump_stop{false};
static pthread_t g_pump_thread = 0;

// ── Base64 (RFC 4648, no line breaks) ─────────────────────────────────────────

static std::string base64_encode(const uint8_t* data, size_t len) {
    static constexpr char B64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= data[i + 2];
        out += B64[(v >> 18) & 63];
        out += B64[(v >> 12) & 63];
        out += (i + 1 < len) ? B64[(v >> 6) & 63] : '=';
        out += (i + 2 < len) ? B64[v & 63] : '=';
    }
    return out;
}

// ── WebSocket helpers ─────────────────────────────────────────────────────────

static std::string ws_accept_key(const std::string& key) {
    static constexpr char GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const std::string concat = key + GUID;
#if defined(__APPLE__)
    uint8_t sha1[CC_SHA1_DIGEST_LENGTH];
    CC_SHA1(concat.data(), static_cast<CC_LONG>(concat.size()), sha1);
    return base64_encode(sha1, CC_SHA1_DIGEST_LENGTH);
#else
    uint8_t sha1[SHA_DIGEST_LENGTH];
    SHA1(reinterpret_cast<const unsigned char*>(concat.data()), concat.size(), sha1);
    return base64_encode(sha1, SHA_DIGEST_LENGTH);
#endif
}

static void ws_send_text(int fd, const char* data, size_t len) {
    uint8_t header[10];
    size_t hlen;
    header[0] = 0x81; // FIN + text opcode
    if (len < 126) {
        header[1] = static_cast<uint8_t>(len);
        hlen = 2;
    } else if (len < 65536) {
        header[1] = 126;
        header[2] = (len >> 8) & 0xff;
        header[3] = len & 0xff;
        hlen = 4;
    } else {
        header[1] = 127;
        for (int i = 0; i < 8; i++)
            header[2 + i] = (len >> (56 - 8 * i)) & 0xff;
        hlen = 10;
    }
    ::write(fd, header, hlen); // best-effort; ignore EPIPE
    ::write(fd, data, len);
}

static void ws_broadcast(const char* data, size_t len) {
    std::lock_guard lock(g_ws_mutex);
    std::vector<int> alive;
    alive.reserve(g_ws_clients.size());
    for (int fd : g_ws_clients) {
        ws_send_text(fd, data, len);
        char tmp;
        const int r = static_cast<int>(recv(fd, &tmp, 1, MSG_PEEK | MSG_DONTWAIT));
        if (r == 0)
            ::close(fd);
        else
            alive.push_back(fd);
    }
    g_ws_clients = std::move(alive);
}

// ── Embedded dashboard HTML ───────────────────────────────────────────────────

static const char INDEX_HTML[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<title>tty-ws live</title>
<style>
:root{--bg:#0d1117;--panel:#161b22;--border:#30363d;--green:#3fb950;--yellow:#d29922;--red:#f85149;--text:#c9d1d9;--dim:#8b949e;--mono:'JetBrains Mono','Fira Code','Cascadia Code',monospace}
*{box-sizing:border-box;margin:0;padding:0}
body{background:var(--bg);color:var(--text);font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;display:flex;flex-direction:column;height:100vh;overflow:hidden}
header{display:flex;align-items:center;gap:12px;padding:10px 16px;border-bottom:1px solid var(--border);flex-shrink:0}
h1{font-size:.95rem;font-weight:600;letter-spacing:-.01em}
.badge{font-size:.65rem;font-weight:700;padding:2px 9px;border-radius:20px;border:1px solid;letter-spacing:.06em;text-transform:uppercase}
.badge.live{border-color:var(--green);color:var(--green)}
.badge.dead{border-color:var(--red);color:var(--red)}
.dot{display:inline-block;width:6px;height:6px;border-radius:50%;background:currentColor;margin-right:4px}
.badge.live .dot{animation:blink 1.4s infinite}
@keyframes blink{0%,100%{opacity:1}50%{opacity:.15}}
.stats{margin-left:auto;font-size:.7rem;color:var(--dim);font-family:var(--mono)}
.toolbar{display:flex;align-items:center;gap:8px;padding:6px 14px;border-bottom:1px solid var(--border);flex-shrink:0;background:var(--panel)}
.toolbar label{font-size:.72rem;color:var(--dim)}
input[type=text]{background:#0d1117;border:1px solid var(--border);border-radius:4px;color:var(--text);padding:3px 8px;font-size:.72rem;font-family:var(--mono);width:220px}
button{background:var(--panel);border:1px solid var(--border);border-radius:4px;color:var(--text);padding:3px 10px;font-size:.72rem;cursor:pointer}
button:hover{border-color:var(--dim)}
button.danger:hover{border-color:var(--red);color:var(--red)}
#term{flex:1;overflow-y:scroll;padding:10px 14px;font-family:var(--mono);font-size:.75rem;line-height:1.55;white-space:pre-wrap;word-break:break-all}
.c0{color:#555}.c1{color:var(--red)}.c2{color:var(--green)}.c3{color:var(--yellow)}
.c4{color:#58a6ff}.c5{color:#bc8cff}.c6{color:#39c5cf}.c7{color:var(--text)}
.bold{font-weight:700}
.jit-tier1{color:#3a8}.jit-tier2{color:#5a9}.jit-tier3{color:#58a6ff}.jit-tier4{color:#bc8cff}
.jit-native{color:var(--dim)}.jit-deopt{color:var(--yellow)}.jit-gc{color:var(--green)}
</style>
</head>
<body>
<header>
  <h1>tty-ws <span style="color:var(--dim);font-weight:400">live stream</span></h1>
  <span class="badge dead" id="badge"><span class="dot"></span><span id="badge-text">connecting</span></span>
  <span class="stats" id="stats">0 lines · 0 bytes</span>
</header>
<div class="toolbar">
  <label>filter</label>
  <input type="text" id="filter" placeholder="regex, e.g. Math|GC|deopt">
  <button onclick="clearLog()" class="danger">clear</button>
  <button onclick="toggleScroll()" id="scroll-btn">⏬ auto-scroll ON</button>
  <button onclick="downloadLog()">⬇ download</button>
</div>
<div id="term"></div>
<script>
const term=document.getElementById('term'),badge=document.getElementById('badge'),
      badgeText=document.getElementById('badge-text'),statsEl=document.getElementById('stats'),
      filterEl=document.getElementById('filter'),scrollBtn=document.getElementById('scroll-btn');
let lines=0,bytes=0,autoScroll=true,allLines=[];
function toggleScroll(){autoScroll=!autoScroll;scrollBtn.textContent=autoScroll?'⏬ auto-scroll ON':'⏸ auto-scroll OFF';}
function clearLog(){term.innerHTML='';lines=0;bytes=0;allLines=[];statsEl.textContent='0 lines · 0 bytes';}
function downloadLog(){const b=new Blob([allLines.join('')],{type:'text/plain'});const a=document.createElement('a');a.href=URL.createObjectURL(b);a.download='tty_ws.log';a.click();}
filterEl.addEventListener('input',()=>{const pat=filterEl.value;let re=null;try{re=pat?new RegExp(pat,'i'):null;}catch{}for(const d of term.children)d.style.display=(!re||re.test(d.textContent))?'':'none';});
function stripAnsi(s){return s.replace(/\x1b\[[0-9;]*m/g,'');}
function colorize(raw){const s=stripAnsi(raw);if(/\[gc\]|\[GC\]|Pause|G1|CMS|Shenandoah/.test(s))return`<span class="jit-gc">${esc(s)}</span>`;const m=s.match(/^\s*(\d+)\s+(\d+)\s*([\!bn ]*)\s*([0-9]+)\s+(.*)/);if(m){const tier=parseInt(m[4]),cls=m[5]||'',deopt=cls.includes('made not entrant')||cls.includes('made zombie');if(deopt)return`<span class="jit-deopt">${esc(s)}</span>`;const tc=tier===1?'jit-tier1':tier===2?'jit-tier2':tier===3?'jit-tier3':tier===4?'jit-tier4':'jit-native';return`<span class="${tc}">${esc(s)}</span>`;}return esc(s);}
function esc(s){return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');}
function appendText(text){bytes+=text.length;allLines.push(text);const pat=filterEl.value;let re=null;try{re=pat?new RegExp(pat,'i'):null;}catch{}const parts=text.split('\n');const frag=document.createDocumentFragment();for(const part of parts){if(!part)continue;lines++;const div=document.createElement('div');div.innerHTML=colorize(part);if(re&&!re.test(stripAnsi(part)))div.style.display='none';frag.appendChild(div);}term.appendChild(frag);statsEl.textContent=`${lines.toLocaleString()} lines · ${(bytes/1024).toFixed(1)} KB`;if(autoScroll)term.scrollTop=term.scrollHeight;}
function connect(){const ws=new WebSocket(`ws://${location.host}/ws`);ws.onopen=()=>{badge.className='badge live';badgeText.textContent='live';};ws.onmessage=e=>appendText(e.data);ws.onclose=ws.onerror=()=>{badge.className='badge dead';badgeText.textContent='disconnected';setTimeout(connect,2000);};}
connect();
</script>
</body>
</html>
)HTML";

// ── HTTP request parser ────────────────────────────────────────────────────────

struct HttpRequest {
    std::string method, path, ws_key;
    bool is_ws_upgrade = false;

    static HttpRequest parse(const char* buf, size_t len) {
        HttpRequest r;
        const std::string_view s{buf, len};

        const auto eol = s.find("\r\n");
        if (eol == std::string_view::npos) return r;

        const auto line = s.substr(0, eol);
        const auto sp1 = line.find(' ');
        const auto sp2 = line.rfind(' ');
        if (sp1 == std::string_view::npos || sp2 == sp1) return r;

        r.method = std::string(line.substr(0, sp1));
        r.path = std::string(line.substr(sp1 + 1, sp2 - sp1 - 1));

        for (size_t pos = eol + 2; pos < s.size();) {
            const auto end = s.find("\r\n", pos);
            if (end == std::string_view::npos) break;
            const auto h = s.substr(pos, end - pos);
            pos = end + 2;
            if (h.empty()) break;

            const auto colon = h.find(':');
            if (colon == std::string_view::npos) continue;

            std::string key(h.substr(0, colon));
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char c) { return std::tolower(c); });

            size_t vpos = colon + 1;
            while (vpos < h.size() && (h[vpos] == ' ' || h[vpos] == '\t'))
                ++vpos;
            const std::string val(h.substr(vpos));

            if (key == "sec-websocket-key") r.ws_key = val;
            if (key == "upgrade") {
                std::string v = val;
                std::transform(v.begin(), v.end(), v.begin(),
                               [](unsigned char c) { return std::tolower(c); });
                if (v.find("websocket") != std::string::npos) r.is_ws_upgrade = true;
            }
        }
        return r;
    }
};

// ── HTTP/WS connection handler ─────────────────────────────────────────────────

static void handle_client(int fd) {
    char buf[4096];
    const ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) {
        ::close(fd);
        return;
    }
    buf[n] = '\0';

    const auto req = HttpRequest::parse(buf, static_cast<size_t>(n));

    if (req.is_ws_upgrade && req.path == "/ws") {
        const std::string resp = "HTTP/1.1 101 Switching Protocols\r\n"
                                 "Upgrade: websocket\r\n"
                                 "Connection: Upgrade\r\n"
                                 "Sec-WebSocket-Accept: " +
                                 ws_accept_key(req.ws_key) + "\r\n\r\n";
        ::write(fd, resp.data(), resp.size());
        std::lock_guard lock(g_ws_mutex);
        g_ws_clients.push_back(fd);
        return; // fd owned by broadcast loop
    }

    if (req.method == "GET") {
        char header[256];
        std::snprintf(header, sizeof(header),
                      "HTTP/1.1 200 OK\r\n"
                      "Content-Type: text/html; charset=utf-8\r\n"
                      "Content-Length: %zu\r\n"
                      "Connection: close\r\n\r\n",
                      sizeof(INDEX_HTML) - 1);
        ::write(fd, header, std::strlen(header));
        ::write(fd, INDEX_HTML, sizeof(INDEX_HTML) - 1);
    } else {
        static constexpr char r404[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        ::write(fd, r404, sizeof(r404) - 1);
    }
    ::close(fd);
}

// ── HTTP server thread ─────────────────────────────────────────────────────────

static void* server_thread_fn(void*) {
    g_server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (g_server_fd < 0) {
        ERR("socket() failed");
        return nullptr;
    }

    int yes = 1;
    ::setsockopt(g_server_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(static_cast<uint16_t>(g_config.port));

    if (::bind(g_server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ERR("bind() on port %d failed", g_config.port);
        ::close(g_server_fd);
        return nullptr;
    }
    ::listen(g_server_fd, 8);
    INFO(g_config.verbose, "HTTP+WS server on http://localhost:%d", g_config.port);

    while (g_server_running.load(std::memory_order_acquire)) {
        pollfd pfd{g_server_fd, POLLIN, 0};
        if (::poll(&pfd, 1, 200) <= 0) continue;
        const int client = ::accept(g_server_fd, nullptr, nullptr);
        if (client < 0) continue;

        int* fdp = new (std::nothrow) int(client);
        if (!fdp) {
            ::close(client);
            continue;
        }

        pthread_t t;
        pthread_create(
            &t, nullptr,
            [](void* arg) -> void* {
                const int fd = *static_cast<int*>(arg);
                delete static_cast<int*>(arg);
                handle_client(fd);
                return nullptr;
            },
            fdp);
        pthread_detach(t);
    }
    ::close(g_server_fd);
    g_server_fd = -1;
    return nullptr;
}

// ── Line-assembly and ring buffer ─────────────────────────────────────────────

// Precondition: g_line_mutex held.
static void ring_push_locked(const char* line, size_t n) noexcept {
    if (g_ring_w - g_ring_r >= kRingLines) {
        g_dropped_lines.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (n > kLineCap - 1) n = kLineCap - 1;
    const size_t slot = g_ring_w % kRingLines;
    std::memcpy(g_ring[slot], line, n);
    g_ring_lens[slot] = n;
    ++g_ring_w;
}

// Accumulate bytes from hooked_write into lines; push complete lines into ring.
// Must use only fixed POD buffers (rule 8: no allocation on the tty hot path).
static void line_feed(const char* str, size_t len) noexcept {
    std::lock_guard lock(g_line_mutex);
    while (len > 0) {
        size_t room = kPendingCap - g_pending_len;
        if (room == 0) {
            ring_push_locked(g_pending, g_pending_len);
            g_pending_len = 0;
            room = kPendingCap;
        }
        const char* nl = static_cast<const char*>(std::memchr(str, '\n', len));
        size_t take = nl ? static_cast<size_t>(nl - str) + 1 : len;
        if (take > room) take = room;
        std::memcpy(g_pending + g_pending_len, str, take);
        g_pending_len += take;
        str += take;
        len -= take;
        if (g_pending_len > 0 && g_pending[g_pending_len - 1] == '\n') {
            ring_push_locked(g_pending, g_pending_len);
            g_pending_len = 0;
        }
    }
}

// ── Pump thread ────────────────────────────────────────────────────────────────

static void* pump_thread_fn(void*) {
    for (;;) {
        char popped[kPumpBatch][kLineCap];
        size_t popped_lens[kPumpBatch];
        size_t np = 0;

        {
            std::lock_guard lock(g_line_mutex);
            while (g_ring_r < g_ring_w && np < kPumpBatch) {
                const size_t slot = g_ring_r % kRingLines;
                std::memcpy(popped[np], g_ring[slot], g_ring_lens[slot]);
                popped_lens[np] = g_ring_lens[slot];
                ++np;
                ++g_ring_r;
            }
        }

        for (size_t i = 0; i < np; i++)
            ws_broadcast(popped[i], popped_lens[i]);

        if (np == kPumpBatch) continue; // more queued — drain without sleeping

        if (g_pump_stop.load(std::memory_order_acquire)) {
            // Final drain on shutdown.
            std::lock_guard lock(g_line_mutex);
            while (g_ring_r < g_ring_w) {
                const size_t slot = g_ring_r % kRingLines;
                ws_broadcast(g_ring[slot], g_ring_lens[slot]);
                ++g_ring_r;
            }
            if (g_pending_len > 0) {
                ws_broadcast(g_pending, g_pending_len);
                g_pending_len = 0;
            }
            break;
        }

        constexpr struct timespec kSleep{0, 20 * 1000 * 1000}; // 20 ms
        nanosleep(&kSleep, nullptr);
    }
    return nullptr;
}

// ── Hook ──────────────────────────────────────────────────────────────────────

static void hooked_write(void* self, const char* str, size_t len) noexcept {
    g_stats.writes.fetch_add(1, std::memory_order_relaxed);
    g_stats.bytes.fetch_add(len, std::memory_order_relaxed);

    g_log.append({str, len});

    if (!g_config.skip_original_write)
        if (const auto orig = g_orig_write.load(std::memory_order_acquire)) orig(self, str, len);

    line_feed(str, len);
}

// ── UL (Unified Logging) stdout/stderr hooks ──────────────────────────────────

static void hooked_xlog_write(void* self, const void* dec, const char* msg,
                              XlogWriteFn orig) noexcept {
    if (!g_config.skip_original_write && orig) orig(self, dec, msg);
    if (!msg) return;
    const size_t n = std::strlen(msg);
    g_stats.writes.fetch_add(1, std::memory_order_relaxed);
    g_stats.bytes.fetch_add(n, std::memory_order_relaxed);
    g_log.append({msg, n});
    line_feed(msg, n);
}

static void hooked_xlog_stdout(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stdout);
}
static void hooked_xlog_stderr(void* self, const void* d, const char* msg) noexcept {
    hooked_xlog_write(self, d, msg, g_orig_xlog_stderr);
}

// ── Option parser ─────────────────────────────────────────────────────────────

// Returns false on unknown or malformed options → Agent_OnLoad returns JNI_ERR.
static bool parse_options(const char* options) {
    if (!options || *options == '\0') return true;

    std::string_view input{options};

    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto option = input.substr(0, comma);

        if (option.starts_with("logdir=")) {
            const auto v = option.substr(7);
            if (v.empty()) {
                ERR("logdir= requires a non-empty path");
                return false;
            }
            g_config.path = v;
            g_config.path_is_file = false;

        } else if (option.starts_with("path=") || option.starts_with("file=")) {
            const auto v = option.substr(5);
            if (v.empty()) {
                ERR("path=/file= requires a non-empty value");
                return false;
            }
            g_config.path = v;
            g_config.path_is_file = tty_agents::has_gz_extension(g_config.path);

        } else if (option.starts_with("port=")) {
            const auto v = option.substr(5);
            if (v.empty()) {
                ERR("port= requires a value");
                return false;
            }
            // Convert without strtol to avoid locale dependency.
            int p = 0;
            for (const char c : v) {
                if (c < '0' || c > '9') {
                    ERR("invalid port '%.*s'", static_cast<int>(v.size()), v.data());
                    return false;
                }
                p = p * 10 + (c - '0');
                if (p > 65535) {
                    ERR("port out of range: %d", p);
                    return false;
                }
            }
            if (p < 1) {
                ERR("port must be 1–65535");
                return false;
            }
            g_config.port = p;

        } else if (option == "verbose") {
            g_config.verbose = true;

        } else if (option == "quiet") {
            // no-op: default is already non-verbose; accepted for compatibility

        } else if (option == "skip_original_write") {
            g_config.skip_original_write = true;

        } else if (option == "soft_install") {
            g_config.soft_install = true;

        } else if (option == "capture_ul") {
            g_config.capture_ul = true;

        } else if (!option.empty()) {
            ERR("unknown option '%.*s'", static_cast<int>(option.size()), option.data());
            return false;
        }

        if (comma == std::string_view::npos) break;
        input.remove_prefix(comma + 1);
    }

    return true;
}

// ── Install / uninstall ───────────────────────────────────────────────────────

static bool g_installed = false;

static bool install() {
    if (g_installed) return true;

    void* tty_symbol = hp::find_symbol("libjvm", hp::syms::tty);
    if (!tty_symbol) {
        ERR("_tty not found in libjvm");
        return false;
    }

    void* stream = *static_cast<void**>(tty_symbol);
    if (!stream) {
        ERR("_tty is null");
        return false;
    }

    void** vtable = *static_cast<void***>(stream);

    const int write_slot =
        hp::find_vtable_slot(HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));
    if (write_slot < 0) {
        ERR("could not find defaultStream::write slot");
        return false;
    }

    const auto class_vtable_name = hp::make_vtable_sym("defaultStream");
    auto** class_vtable = static_cast<void**>(hp::find_symbol("libjvm", class_vtable_name.c_str()));

    if (!class_vtable) {
        ERR("defaultStream vtable not found");
        return false;
    }

    if (vtable[write_slot] != class_vtable[2 + write_slot]) {
        ERR("defaultStream::write is already redirected; refusing to chain");
        return false;
    }

    if (!g_patch.prepare(stream, HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long))) {
        ERR("vtable patch prepare failed");
        return false;
    }

    g_orig_write.store(reinterpret_cast<WriteFn>(vtable[write_slot]), std::memory_order_release);

    g_patch.patch_slot(write_slot, reinterpret_cast<void*>(hooked_write));
    g_patch.commit(stream);

    INFO(g_config.verbose, "hook installed at vtable slot %d", write_slot);
    g_installed = true;

    if (g_config.capture_ul) {
        if (g_patch_stdout._init(
                HP_SLOT_INHERITED_ARGS(LogStdoutOutput, LogFileStreamOutput, write, LogDecorations),
                hooked_xlog_stdout))
            g_orig_xlog_stdout = g_patch_stdout.orig;
        else
            INFO(g_config.verbose, "LogStdoutOutput hook failed (UL stdout not captured)");

        if (g_patch_stderr._init(
                HP_SLOT_INHERITED_ARGS(LogStderrOutput, LogFileStreamOutput, write, LogDecorations),
                hooked_xlog_stderr))
            g_orig_xlog_stderr = g_patch_stderr.orig;
        else
            INFO(g_config.verbose, "LogStderrOutput hook failed (UL stderr not captured)");
    }

    return true;
}

static void uninstall() {
    if (g_uninstalled.exchange(true)) return;

    g_server_running.store(false, std::memory_order_release);

    if (g_patch.is_active()) {
        g_patch.shutdown();
        g_orig_write.store(nullptr, std::memory_order_release);
    }

    g_patch_stdout.revert();
    g_patch_stderr.revert();
    g_orig_xlog_stdout = g_orig_xlog_stderr = nullptr;

    // Stop pump thread (it final-drains the ring before exiting).
    if (g_pump_thread) {
        g_pump_stop.store(true, std::memory_order_release);
        pthread_join(g_pump_thread, nullptr);
        g_pump_thread = 0;
    }

    // Close all WS clients.
    {
        std::lock_guard lock(g_ws_mutex);
        for (const int fd : g_ws_clients)
            ::close(fd);
        g_ws_clients.clear();
    }

    g_log.close();

    INFO(g_config.verbose, "closed  captured=%llu writes / %llu bytes  ws-lines-dropped=%llu",
         static_cast<unsigned long long>(g_stats.writes.load()),
         static_cast<unsigned long long>(g_stats.bytes.load()),
         static_cast<unsigned long long>(g_dropped_lines.load()));
}

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    if (!install() && !g_config.soft_install) {
        ERR("hook installation failed (set soft_install to suppress)");
    }
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// ── Agent entry ───────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    if (!parse_options(options)) return JNI_ERR;

    hp::g_log_level = g_config.verbose ? 1 : 0;

    // Attempt early install before VMInit to capture pre-init JIT output.
    {
        void* sym = hp::find_symbol("libjvm", hp::syms::tty);
        if (sym && *static_cast<void**>(sym)) {
            (void)install();
        }
    }

    // Determine gz backup path.
    std::optional<std::filesystem::path> log_path;
    if (g_config.path_is_file) {
        log_path = g_config.path;
    } else {
        log_path = tty_agents::make_log_path(g_config.path);
        if (!log_path) {
            ERR("could not determine log path");
            return JNI_ERR;
        }
    }

    INFO(g_config.verbose, "log file: %s  port: %d", log_path->string().c_str(), g_config.port);

    if (!g_log.open(*log_path)) {
        ERR("failed to open log");
        return JNI_ERR;
    }

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_1_2) != JNI_OK) {
        ERR("GetEnv failed");
        g_log.close();
        return JNI_ERR;
    }

    jvmtiEventCallbacks callbacks{};
    callbacks.VMInit = cb_vm_init;
    callbacks.VMDeath = cb_vm_death;

    if (!hp::setup_events(jvmti, "tty-ws", callbacks,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH})) {
        ERR("JVMTI event setup failed");
        g_log.close();
        return JNI_ERR;
    }

    // Start pump thread before the server so no writes are missed.
    g_pump_stop.store(false, std::memory_order_relaxed);
    if (pthread_create(&g_pump_thread, nullptr, pump_thread_fn, nullptr) != 0) {
        ERR("pump thread create failed — WebSocket streaming disabled");
        g_pump_thread = 0;
    }

    g_server_running.store(true, std::memory_order_release);
    if (pthread_create(&g_server_thread, nullptr, server_thread_fn, nullptr) != 0) {
        ERR("server thread create failed");
        g_server_running.store(false, std::memory_order_relaxed);
    } else {
        pthread_detach(g_server_thread);
    }

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
