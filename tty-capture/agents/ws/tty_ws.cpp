/*
 * tty_ws: stream everything HotSpot prints through its internal `tty` stream
 * live to a browser over WebSocket, and keep a gzip backup of the same text
 * (identical to tty_compressor's output file).
 *
 * Data flow:
 *   hooked_tty_write ─┬─► LogBuffer (gzip backup, closed at VMDeath)
 *   hooked_ul_*      ─┘─► line_feed ─► line ring ─► pump thread ─► ws_broadcast
 *
 *   The hooks only memcpy into fixed buffers (AGENTS.md rule 8); the pump
 *   thread drains the ring every 20 ms and does all socket I/O. A server
 *   thread accepts connections on <bind>:<port> (default 127.0.0.1 only):
 *     GET /           embedded dashboard (filter, auto-scroll, download)
 *     GET /ws         WebSocket upgrade; each tty line is one text frame
 *   Clients only see lines written after they connect.
 *
 * Technique: same _tty per-instance vtable swap (and optional capture_ul UL
 * hooks) as tty_compressor — see agents/common/agent_common.h.
 *
 * Options (comma-separated, -agentpath:libtty_ws.so=<options>):
 *   port=<n>              HTTP/WebSocket port (default 7655)
 *   bind=<ipv4>           listen address (default 127.0.0.1; bind=0.0.0.0 exposes the
 *                         unauthenticated stream to the network — deliberate only)
 *   logdir=<dir>          gz backup directory (default: cwd)
 *   path=<file.gz|dir>    exact gz backup file if it ends in .gz, else a directory
 *   file=<...>            alias for path=
 *   verbose               extra lifecycle messages + stats on stderr
 *   quiet                 suppress the one startup and one exit status line
 *   skip_original_write   capture only — the console no longer sees tty output
 *   soft_install          a failed hook is reported only in verbose mode
 *   capture_ul            also capture -Xlog output written to stdout/stderr
 * Unknown, misplaced or malformed options fail startup (JNI_ERR). A port that
 * is already in use is reported but does not stop the JVM (the gz backup
 * still works).
 *
 * The WebSocket handshake (SHA-1 + base64) is self-contained in ws_handshake.h,
 * so the agent needs no crypto library on either platform.
 *
 * Verified on: SapMachine/OpenJDK 25 aarch64 macOS Sequoia, x86_64 Linux.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "agents/common/agent_common.h"

#include <jni.h>
#include <jvmti.h>

#include "agents/ws/ws_handshake.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

static constexpr std::string_view kAgent = "tty-ws";
static constexpr std::string_view kTag = "ws"; // prefix of the status lines

#define ERR(...) tty_agents::log_error(kAgent, __VA_ARGS__)
#define INFO(...) tty_agents::log_info(g_opts.verbose, kAgent, __VA_ARGS__)

// ── Capture state ─────────────────────────────────────────────────────────────

static tty_agents::Options g_opts;
static tty_agents::LogBuffer<> g_log;
static tty_agents::Stats g_stats;

static hp::InstanceVtablePatch g_tty_patch;
static std::atomic<tty_agents::TtyWriteFn> g_orig_tty_write{nullptr};
static tty_agents::UlHooks g_ul;
static tty_agents::UlDecorations g_dec;
static std::filesystem::path g_log_path; // announced at startup and exit

static bool g_loaded = false; // Agent_OnLoad succeeded once (see already_loaded)
static bool g_install_attempted = false;
static bool g_installed = false;
static std::atomic_bool g_uninstalled{false};

// ── WebSocket server state ────────────────────────────────────────────────────

static std::mutex g_ws_mutex; // guards g_ws_clients
static std::vector<int> g_ws_clients;
static int g_server_fd = -1;
static pthread_t g_server_thread = 0;
static std::atomic_bool g_server_running{false};

// ── Line ring buffer ──────────────────────────────────────────────────────────
// The hooks assemble bytes into lines (g_lines) and push complete lines into
// a fixed ring; the pump thread pops them and broadcasts. When the ring is full
// new lines are dropped (counted in g_dropped_lines) — the tty writer never waits.

static constexpr size_t kLineCap = 1024; // longer lines are split into several frames
static constexpr size_t kRingLines = 512;
static constexpr size_t kPumpBatch = 32;

static std::mutex g_line_mutex; // guards everything below
static tty_agents::LineAssembler<kLineCap> g_lines;
static char g_ring[kRingLines][kLineCap];
static size_t g_ring_lens[kRingLines];
static size_t g_ring_r = 0, g_ring_w = 0;

static std::atomic<uint64_t> g_dropped_lines{0};
static std::atomic_bool g_pump_stop{false};
static pthread_t g_pump_thread = 0;

// ── WebSocket I/O ─────────────────────────────────────────────────────────────

// Write all of `len` bytes; false if the peer is gone. Never raises SIGPIPE
// (the JVM ignores it by default, but not under -Xrs).
static bool send_all(int fd, const void* data, size_t len) {
#ifdef MSG_NOSIGNAL
    constexpr int kFlags = MSG_NOSIGNAL;
#else
    constexpr int kFlags = 0; // macOS: SO_NOSIGPIPE is set on each client socket
#endif
    const char* p = static_cast<const char*>(data);
    while (len > 0) {
        const ssize_t n = ::send(fd, p, len, kFlags);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

// Send one unmasked text frame (server→client frames are never masked).
static bool ws_send_text(int fd, const char* data, size_t len) {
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
    return send_all(fd, header, hlen) && send_all(fd, data, len);
}

// Send one line to every connected client; drop clients that went away.
static void ws_broadcast(const char* data, size_t len) {
    std::lock_guard lock(g_ws_mutex);
    std::vector<int> alive;
    alive.reserve(g_ws_clients.size());
    for (int fd : g_ws_clients) {
        char tmp;
        const bool peer_closed = recv(fd, &tmp, 1, MSG_PEEK | MSG_DONTWAIT) == 0;
        if (peer_closed || !ws_send_text(fd, data, len))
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

// Serve one connection: a WebSocket upgrade on /ws joins the broadcast list,
// any other GET gets the dashboard, everything else a 404.
static void handle_client(int fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    char buf[4096];
    const ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) {
        ::close(fd);
        return;
    }
    buf[n] = '\0';

    const auto req = HttpRequest::parse(buf, static_cast<size_t>(n));

    if (req.is_ws_upgrade && req.path == "/ws" && !req.ws_key.empty()) {
        const std::string resp = "HTTP/1.1 101 Switching Protocols\r\n"
                                 "Upgrade: websocket\r\n"
                                 "Connection: Upgrade\r\n"
                                 "Sec-WebSocket-Accept: " +
                                 ws::accept_key(req.ws_key) + "\r\n\r\n";
        if (!send_all(fd, resp.data(), resp.size())) {
            ::close(fd);
            return;
        }
        std::lock_guard lock(g_ws_mutex);
        g_ws_clients.push_back(fd);
        return; // fd now owned by ws_broadcast / uninstall
    }

    if (req.method == "GET") {
        char header[256];
        const int hlen = std::snprintf(header, sizeof(header),
                                       "HTTP/1.1 200 OK\r\n"
                                       "Content-Type: text/html; charset=utf-8\r\n"
                                       "Content-Length: %zu\r\n"
                                       "Connection: close\r\n\r\n",
                                       sizeof(INDEX_HTML) - 1);
        if (send_all(fd, header, static_cast<size_t>(hlen)))
            send_all(fd, INDEX_HTML, sizeof(INDEX_HTML) - 1);
    } else {
        static constexpr char r404[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        send_all(fd, r404, sizeof(r404) - 1);
    }
    ::close(fd);
}

// ── HTTP server thread ─────────────────────────────────────────────────────────

// Accept loop on <bind>:<port> (default 127.0.0.1); one short-lived thread per connection.
// Polls with a 200 ms timeout so uninstall() can stop it via g_server_running.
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
    if (::inet_pton(AF_INET, g_opts.bind.c_str(), &addr.sin_addr) != 1) { // validated at load
        ERR("bad bind address '%s' — live streaming disabled", g_opts.bind.c_str());
        ::close(g_server_fd);
        return nullptr;
    }
    addr.sin_port = htons(static_cast<uint16_t>(g_opts.port));

    if (::bind(g_server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ERR("cannot listen on port %d: %s — live streaming disabled, gz backup still "
            "written (pick another port with port=<n>)",
            g_opts.port, std::strerror(errno));
        tty_agents::log_notice(g_opts.quiet, kTag,
                               "streaming disabled (cannot listen on %s:%d), "
                               "gz backup → %s",
                               g_opts.bind.c_str(), g_opts.port, g_log_path.c_str());
        ::close(g_server_fd);
        return nullptr;
    }
    ::listen(g_server_fd, 8);
    INFO("HTTP+WS server on http://localhost:%d", g_opts.port);
    tty_agents::log_notice(g_opts.quiet, kTag, "streaming on http://%s:%d (backup → %s)",
                           g_opts.bind.c_str(), g_opts.port, g_log_path.c_str());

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
        const int rc = pthread_create(
            &t, nullptr,
            [](void* arg) -> void* {
                const int fd = *static_cast<int*>(arg);
                delete static_cast<int*>(arg);
                handle_client(fd);
                return nullptr;
            },
            fdp);
        if (rc != 0) {
            delete fdp;
            ::close(client);
            continue;
        }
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
    n = std::min(n, kLineCap);
    const size_t slot = g_ring_w % kRingLines;
    std::memcpy(g_ring[slot], line, n);
    g_ring_lens[slot] = n;
    ++g_ring_w;
}

// Hot path: assemble writes into lines and queue complete lines for the pump.
static void line_feed(const char* str, size_t len) noexcept {
    std::lock_guard lock(g_line_mutex);
    g_lines.feed(str, len, ring_push_locked);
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
            g_lines.flush(ws_broadcast); // trailing partial line
            break;
        }

        constexpr struct timespec kSleep{0, 20 * 1000 * 1000}; // 20 ms
        nanosleep(&kSleep, nullptr);
    }
    return nullptr;
}

// ── Hooks (hot path: fixed buffers + atomics only) ────────────────────────────

static void capture(const char* str, size_t len) noexcept {
    g_log.append({str, len});
    line_feed(str, len);
}

static void hooked_tty_write(void* self, const char* str, size_t len) noexcept {
    g_stats.count_text(str, len);
    capture(str, len);
    if (g_opts.skip_original_write) return;
    if (const auto orig = g_orig_tty_write.load(std::memory_order_acquire)) orig(self, str, len);
}

static void on_ul_write(tty_agents::UlWriteFn orig, void* self, const void* decorations,
                        const char* msg) noexcept {
    if (!g_opts.skip_original_write && orig) orig(self, decorations, msg);
    if (!msg) return;
    const size_t len = std::strlen(msg);
    g_stats.count(len, 1);
    // UL passes the bare message: re-add "[uptime][level][tags] " and the newline.
    tty_agents::emit_ul_line(g_dec, decorations, msg, len, capture);
}
static void hooked_ul_stdout(void* self, const void* d, const char* msg) noexcept {
    on_ul_write(g_ul.out.orig, self, d, msg);
}
static void hooked_ul_stderr(void* self, const void* d, const char* msg) noexcept {
    on_ul_write(g_ul.err.orig, self, d, msg);
}

// ── Install / uninstall ───────────────────────────────────────────────────────

// Hooks tty (and UL if requested). Tried at most once: every failure except
// "tty not initialised yet" (handled by the caller) is permanent.
static bool install() {
    if (g_install_attempted) return g_installed;
    g_install_attempted = true;

    int slot = -1;
    const auto r =
        tty_agents::install_tty_hook(g_tty_patch, hooked_tty_write, g_orig_tty_write, &slot);
    if (r != tty_agents::TtyHookResult::kInstalled) {
        if (g_opts.soft_install)
            INFO("tty hook not installed: %s (soft_install: continuing)", tty_agents::describe(r));
        else
            ERR("tty hook not installed: %s — tty output will NOT be captured "
                "(add soft_install to silence this)",
                tty_agents::describe(r));
        return false;
    }
    INFO("hooked defaultStream::write (vtable slot %d)", slot);

    if (g_opts.capture_ul) {
        g_dec.resolve();
        if (!g_dec.available())
            INFO("LogDecorations::decoration not resolved — UL lines are captured undecorated");
        g_ul.install(hooked_ul_stdout, hooked_ul_stderr, g_opts.verbose, kAgent);
    }

    g_installed = true;
    return true;
}

// Shared cleanup for VMDeath and Agent_OnUnload; runs once.
static void uninstall() {
    if (g_uninstalled.exchange(true)) return;

    g_server_running.store(false, std::memory_order_release); // server thread exits within 200 ms

    if (g_tty_patch.is_active()) g_tty_patch.shutdown();
    g_orig_tty_write.store(nullptr, std::memory_order_release);
    g_ul.revert();

    // The pump thread drains the ring (and any partial line) before exiting.
    if (g_pump_thread) {
        g_pump_stop.store(true, std::memory_order_release);
        pthread_join(g_pump_thread, nullptr);
        g_pump_thread = 0;
    }
    {
        std::lock_guard lock(g_ws_mutex);
        for (const int fd : g_ws_clients)
            ::close(fd);
        g_ws_clients.clear();
    }

    const auto written = g_log.close();
    INFO("closed  captured=%llu writes / %llu bytes  ws-lines-dropped=%llu",
         static_cast<unsigned long long>(g_stats.writes.load()),
         static_cast<unsigned long long>(g_stats.bytes.load()),
         static_cast<unsigned long long>(g_dropped_lines.load()));
    if (written.empty())
        tty_agents::log_notice(g_opts.quiet, kTag, "nothing captured, no gz backup written");
    else
        tty_agents::log_notice(g_opts.quiet, kTag, "captured %llu lines / %llu bytes → %s",
                               static_cast<unsigned long long>(g_stats.lines.load()),
                               static_cast<unsigned long long>(g_stats.bytes.load()),
                               written.string().c_str());
}

// ── JVMTI ─────────────────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    install();
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    if (tty_agents::already_loaded(g_loaded, kAgent)) return JNI_OK;
    if (!tty_agents::parse_options(options, g_opts,
                                   tty_agents::kLogFileOptions | tty_agents::kPortOption, kAgent))
        return JNI_ERR;
    hp::g_log_level = g_opts.verbose ? 1 : 0;

    // Open the backup first: a bad path must fail startup before anything is patched.
    const auto log_path = tty_agents::resolve_log_path(g_opts);
    if (!log_path) {
        ERR("could not build a log file name");
        return JNI_ERR;
    }
    INFO("log file: %s  bind: %s  port: %d", log_path->string().c_str(), g_opts.bind.c_str(),
         g_opts.port);
    if (!g_log.open(*log_path)) return JNI_ERR;
    g_log_path = *log_path;

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&jvmti), JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        ERR("GetEnv(JVMTI) failed");
        g_log.close();
        return JNI_ERR;
    }

    // tty usually exists already at OnLoad; hooking now also captures output
    // printed before VMInit. Otherwise VMInit installs the hook.
    if (tty_agents::tty_initialised()) install();

    jvmtiEventCallbacks callbacks{};
    callbacks.VMInit = cb_vm_init;
    callbacks.VMDeath = cb_vm_death;
    if (!hp::setup_events(jvmti, "tty-ws", callbacks,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH})) {
        uninstall();
        return JNI_ERR;
    }

    // Pump first so no line pushed before the server is up gets stranded.
    g_pump_stop.store(false, std::memory_order_relaxed);
    if (pthread_create(&g_pump_thread, nullptr, pump_thread_fn, nullptr) != 0) {
        ERR("pump thread create failed — WebSocket streaming disabled");
        g_pump_thread = 0;
    }

    g_server_running.store(true, std::memory_order_release);
    if (pthread_create(&g_server_thread, nullptr, server_thread_fn, nullptr) != 0) {
        ERR("server thread create failed — WebSocket streaming disabled");
        g_server_running.store(false, std::memory_order_relaxed);
    } else {
        pthread_detach(g_server_thread);
    }
    g_loaded = true;
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
