/*
 * tty_hijack_ws: same vtable-swap technique as tty_hijack.cpp, but instead of
 * (only) writing a gz file it pushes every intercepted tty write to a live
 * WebSocket dashboard served on http://localhost:7655.
 *
 * The agent is self-contained — no external libraries beyond zlib and the
 * macOS CommonCrypto framework (both ship with macOS):
 *   • HTTP server: plain BSD sockets, single background thread
 *   • WebSocket upgrade: SHA-1 via <CommonCrypto/CommonDigest.h>, base64 hand-rolled
 *   • WebSocket frames: text frames only, no fragmentation, no masking (server→client)
 *   • gz file: same as tty_hijack.cpp, written on VMDeath
 *
 * Usage:
 *   java -agentpath:.../libtty_hijack_ws.dylib \
 *        -XX:+PrintCompilation -Xlog:gc:stderr -cp . TtyDemo
 *   # then open http://localhost:7655 in a browser
 *
 * Options (comma-separated after the =):
 *   port=<n>        HTTP/WS port (default 7655)
 *   logdir=<path>   directory for tty_hijack_ws_<pid>.log.gz (default: .)
 *   quiet           suppress [TTY-HIJACK-WS] stderr prefix
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../hotpatch/hotpatch.h"

#include <jvmti.h>
#include <jni.h>

#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <pthread.h>
#include <zlib.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>

#include <CommonCrypto/CommonDigest.h> // SHA-1, ships with macOS

#include <string>
#include <vector>
#include <mutex>
#include <algorithm>

// ─────────────────────────────────────────────────────────────────────────────
// Configuration / globals
// ─────────────────────────────────────────────────────────────────────────────

static int g_port = 7655;
static char g_logdir[1024] = ".";
static bool g_quiet = false;

typedef void (*write_fn_t)(void*, const char*, size_t);
static write_fn_t g_orig_write = nullptr;
static hp::InstanceVtablePatch g_patch;

// gz log buffer
struct LogBuffer {
    char* data = nullptr;
    size_t size = 0, capacity = 0;
    bool init(size_t n) {
        data = (char*)malloc(n);
        if (!data) return false;
        capacity = n;
        return true;
    }
    void append(const char* s, size_t n) {
        if (size + n > capacity) {
            size_t c = capacity * 2 + n;
            char* p = (char*)realloc(data, c);
            if (!p) return;
            data = p;
            capacity = c;
        }
        memcpy(data + size, s, n);
        size += n;
    }
    void destroy() {
        free(data);
        data = nullptr;
        size = capacity = 0;
    }
};
static LogBuffer g_log;

// ─────────────────────────────────────────────────────────────────────────────
// WebSocket server state
// ─────────────────────────────────────────────────────────────────────────────

static std::mutex g_ws_mutex;
static std::vector<int> g_ws_clients; // connected websocket fds
static int g_server_fd = -1;
static pthread_t g_server_thread;
static volatile bool g_server_running = false;

// Line buffer: the JVM writes each token of a PrintCompilation line as a
// separate write() call. We accumulate until \n then broadcast one frame.
static std::string g_line_buf;
static std::mutex g_line_mutex;

// ─────────────────────────────────────────────────────────────────────────────
// Base64 encoder (RFC 4648, no line breaks)
// ─────────────────────────────────────────────────────────────────────────────

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static std::string base64_encode(const uint8_t* data, size_t len) {
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        out += B64[(v >> 18) & 63];
        out += B64[(v >> 12) & 63];
        out += (i + 1 < len) ? B64[(v >> 6) & 63] : '=';
        out += (i + 2 < len) ? B64[v & 63] : '=';
    }
    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// WebSocket helpers
// ─────────────────────────────────────────────────────────────────────────────

// Build WebSocket accept key from Sec-WebSocket-Key header value
static std::string ws_accept_key(const std::string& key) {
    static const char GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string concat = key + GUID;
    uint8_t sha1[CC_SHA1_DIGEST_LENGTH];
    CC_SHA1(concat.data(), (CC_LONG)concat.size(), sha1);
    return base64_encode(sha1, CC_SHA1_DIGEST_LENGTH);
}

// Send a WebSocket text frame (server→client, no masking required)
static void ws_send_text(int fd, const char* data, size_t len) {
    uint8_t header[10];
    size_t hlen;
    header[0] = 0x81; // FIN + opcode text
    if (len < 126) {
        header[1] = (uint8_t)len;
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
    // best-effort: ignore EPIPE
    (void)::write(fd, header, hlen);
    (void)::write(fd, data, len);
}

// Broadcast to all connected WS clients; remove dead ones
static void ws_broadcast(const char* data, size_t len) {
    std::lock_guard<std::mutex> lk(g_ws_mutex);
    std::vector<int> alive;
    for (int fd : g_ws_clients) {
        ws_send_text(fd, data, len);
        // Check if fd is still alive with a zero-byte peek
        char tmp;
        // NOLINTNEXTLINE(clang-analyzer-unix.BlockInCriticalSection) - MSG_DONTWAIT never blocks
        int r = (int)recv(fd, &tmp, 1, MSG_PEEK | MSG_DONTWAIT);
        if (r == 0) {
            close(fd);
        } // clean close
        else
            alive.push_back(fd);
    }
    g_ws_clients = std::move(alive);
}

// ─────────────────────────────────────────────────────────────────────────────
// Embedded HTML page
// ─────────────────────────────────────────────────────────────────────────────

static const char INDEX_HTML[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<title>tty-hijack live</title>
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
/* ANSI color classes */
.c0{color:#555}.c1{color:var(--red)}.c2{color:var(--green)}.c3{color:var(--yellow)}
.c4{color:#58a6ff}.c5{color:#bc8cff}.c6{color:#39c5cf}.c7{color:var(--text)}
.bold{font-weight:700}
/* PrintCompilation coloring */
.jit-tier1{color:#3a8}
.jit-tier2{color:#5a9}
.jit-tier3{color:#58a6ff}
.jit-tier4{color:#bc8cff}
.jit-native{color:var(--dim)}
.jit-deopt{color:var(--yellow)}
.jit-gc{color:var(--green)}
</style>
</head>
<body>
<header>
  <h1>tty-hijack <span style="color:var(--dim);font-weight:400">live stream</span></h1>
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
const term = document.getElementById('term');
const badge = document.getElementById('badge');
const badgeText = document.getElementById('badge-text');
const statsEl = document.getElementById('stats');
const filterEl = document.getElementById('filter');
const scrollBtn = document.getElementById('scroll-btn');

let lines = 0, bytes = 0, autoScroll = true, allLines = [];

function toggleScroll() {
  autoScroll = !autoScroll;
  scrollBtn.textContent = autoScroll ? '⏬ auto-scroll ON' : '⏸ auto-scroll OFF';
}

function clearLog() {
  term.innerHTML = ''; lines = 0; bytes = 0; allLines = [];
  statsEl.textContent = '0 lines · 0 bytes';
}

function downloadLog() {
  const blob = new Blob([allLines.join('')], {type:'text/plain'});
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'tty_hijack_live.log';
  a.click();
}

// Apply filter: show/hide existing lines
filterEl.addEventListener('input', () => {
  const pat = filterEl.value;
  let re = null;
  try { re = pat ? new RegExp(pat, 'i') : null; } catch {}
  for (const div of term.children) {
    div.style.display = (!re || re.test(div.textContent)) ? '' : 'none';
  }
});

// ANSI escape code stripper for text content matching
function stripAnsi(s) {
  return s.replace(/\x1b\[[0-9;]*m/g,'');
}

// Colorize a line of JVM output
function colorize(raw) {
  const s = stripAnsi(raw);
  // GC log lines
  if (/\[gc\]|\[GC\]|Pause|G1|CMS|Shenandoah/.test(s)) {
    return `<span class="jit-gc">${esc(s)}</span>`;
  }
  // PrintCompilation: "NNN  ID  [!]  tier  ClassName::method (bytes)"
  const m = s.match(/^\s*(\d+)\s+(\d+)\s*([\!bn ]*)\s*([0-9]+)\s+(.*)/);
  if (m) {
    const tier = parseInt(m[4]);
    const cls = m[5] || '';
    const deopt = cls.includes('made not entrant') || cls.includes('made zombie');
    if (deopt) return `<span class="jit-deopt">${esc(s)}</span>`;
    const tc = tier===1?'jit-tier1':tier===2?'jit-tier2':tier===3?'jit-tier3':tier===4?'jit-tier4':'jit-native';
    return `<span class="${tc}">${esc(s)}</span>`;
  }
  return esc(s);
}

function esc(s) {
  return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');
}

function appendText(text) {
  bytes += text.length;
  allLines.push(text);

  const pat = filterEl.value;
  let re = null;
  try { re = pat ? new RegExp(pat, 'i') : null; } catch {}

  // Split on newlines, create a div per line
  const parts = text.split('\n');
  const frag = document.createDocumentFragment();
  for (const part of parts) {
    if (!part) continue;
    lines++;
    const div = document.createElement('div');
    div.innerHTML = colorize(part);
    if (re && !re.test(stripAnsi(part))) div.style.display = 'none';
    frag.appendChild(div);
  }
  term.appendChild(frag);
  statsEl.textContent = `${lines.toLocaleString()} lines · ${(bytes/1024).toFixed(1)} KB`;
  if (autoScroll) term.scrollTop = term.scrollHeight;
}

// WebSocket connection with reconnect
function connect() {
  const ws = new WebSocket(`ws://${location.host}/ws`);

  ws.onopen = () => {
    badge.className = 'badge live';
    badgeText.textContent = 'live';
  };

  ws.onmessage = e => appendText(e.data);

  ws.onclose = ws.onerror = () => {
    badge.className = 'badge dead';
    badgeText.textContent = 'disconnected';
    setTimeout(connect, 2000);
  };
}

connect();
</script>
</body>
</html>
)HTML";

// ─────────────────────────────────────────────────────────────────────────────
// HTTP request parsing (just enough for GET + WebSocket upgrade)
// ─────────────────────────────────────────────────────────────────────────────

struct HttpRequest {
    std::string method, path;
    std::string ws_key;
    bool is_ws_upgrade = false;

    static HttpRequest parse(const char* buf, size_t len) {
        HttpRequest r;
        std::string s(buf, len);
        // first line: METHOD PATH HTTP/1.x
        size_t eol = s.find("\r\n");
        if (eol == std::string::npos) return r;
        std::string line = s.substr(0, eol);
        size_t sp1 = line.find(' ');
        size_t sp2 = line.rfind(' ');
        if (sp1 == std::string::npos || sp2 == sp1) return r;
        r.method = line.substr(0, sp1);
        r.path = line.substr(sp1 + 1, sp2 - sp1 - 1);

        // scan headers
        size_t pos = eol + 2;
        while (pos < s.size()) {
            size_t end = s.find("\r\n", pos);
            if (end == std::string::npos) break;
            std::string h = s.substr(pos, end - pos);
            pos = end + 2;
            if (h.empty()) break;
            // lowercase key
            size_t colon = h.find(':');
            if (colon == std::string::npos) continue;
            std::string key = h.substr(0, colon);
            std::transform(key.begin(), key.end(), key.begin(), ::tolower);
            // Skip optional whitespace after ':'.  substr(colon + 2) would throw
            // std::out_of_range on a bare "Key:" header (remote request lines
            // arrive from peers we do not control; an uncaught exception means
            // std::terminate on the HTTP handler thread).
            size_t vpos = colon + 1;
            while (vpos < h.size() && (h[vpos] == ' ' || h[vpos] == '\t')) {
                vpos++;
            }
            std::string val = h.substr(vpos);
            if (key == "sec-websocket-key") r.ws_key = val;
            if (key == "upgrade") {
                std::string v = val;
                std::transform(v.begin(), v.end(), v.begin(), ::tolower);
                if (v.find("websocket") != std::string::npos) r.is_ws_upgrade = true;
            }
        }
        return r;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
// Handle one HTTP/WebSocket connection
// ─────────────────────────────────────────────────────────────────────────────

static void handle_client(int fd) {
    char buf[4096];
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) {
        close(fd);
        return;
    }
    buf[n] = '\0';

    auto req = HttpRequest::parse(buf, (size_t)n);

    if (req.is_ws_upgrade && req.path == "/ws") {
        // WebSocket handshake
        std::string accept = ws_accept_key(req.ws_key);
        std::string resp = "HTTP/1.1 101 Switching Protocols\r\n"
                           "Upgrade: websocket\r\n"
                           "Connection: Upgrade\r\n"
                           "Sec-WebSocket-Accept: " +
                           accept + "\r\n\r\n";
        ::write(fd, resp.data(), resp.size());

        // Register as live client
        {
            std::lock_guard<std::mutex> lk(g_ws_mutex);
            g_ws_clients.push_back(fd);
        }
        // fd is now owned by broadcast loop — don't close here
        HP_DBG("websocket client connected (fd=%d)", fd);
        return;
    }

    // Serve the HTML page for any other GET
    if (req.method == "GET") {
        char header[256];
        snprintf(header, sizeof(header),
                 "HTTP/1.1 200 OK\r\n"
                 "Content-Type: text/html; charset=utf-8\r\n"
                 "Content-Length: %zu\r\n"
                 "Connection: close\r\n\r\n",
                 sizeof(INDEX_HTML) - 1);
        ::write(fd, header, strlen(header));
        ::write(fd, INDEX_HTML, sizeof(INDEX_HTML) - 1);
    } else {
        const char* r404 = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        ::write(fd, r404, strlen(r404));
    }
    close(fd);
}

// ─────────────────────────────────────────────────────────────────────────────
// HTTP server thread
// ─────────────────────────────────────────────────────────────────────────────

static void* server_thread(void*) {
    g_server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_server_fd < 0) {
        perror("tty_hijack_ws: socket");
        return nullptr;
    }

    int yes = 1;
    setsockopt(g_server_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)g_port);

    if (bind(g_server_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("tty_hijack_ws: bind");
        close(g_server_fd);
        return nullptr;
    }
    listen(g_server_fd, 8);
    HP_INFO("HTTP+WS server on http://localhost:%d", g_port);

    while (g_server_running) {
        pollfd pfd{g_server_fd, POLLIN, 0};
        if (poll(&pfd, 1, 200) <= 0) continue;
        int client = accept(g_server_fd, nullptr, nullptr);
        if (client < 0) continue;
        // handle in a detached thread (connections are short-lived except WS)
        pthread_t t;
        int* fdp = new int(client);
        pthread_create(
            &t, nullptr,
            [](void* arg) -> void* {
                int fd = *(int*)arg;
                delete (int*)arg;
                handle_client(fd);
                return nullptr;
            },
            fdp);
        pthread_detach(t);
    }
    close(g_server_fd);
    return nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
// tty hook
// ─────────────────────────────────────────────────────────────────────────────

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void hooked_write(void* self, const char* str, size_t len) {
    pthread_mutex_lock(&g_lock);

    g_log.append(str, len);

    if (!g_quiet) {
        static const char prefix[] = "\033[33m[TTY-HIJACK-WS]\033[0m ";
        ::write(STDERR_FILENO, prefix, sizeof(prefix) - 1);
    }
    if (g_orig_write) g_orig_write(self, str, len);

    pthread_mutex_unlock(&g_lock);

    // Broadcast outside the lock to avoid potential deadlock with WS send.
    // Buffer until newline so each WS frame is one complete line.
    {
        std::lock_guard<std::mutex> lk(g_line_mutex);
        g_line_buf.append(str, len);
        // Flush all complete lines
        size_t pos = 0;
        while (true) {
            size_t nl = g_line_buf.find('\n', pos);
            if (nl == std::string::npos) break;
            std::string line = g_line_buf.substr(pos, nl - pos + 1); // include \n
            ws_broadcast(line.c_str(), line.size());
            pos = nl + 1;
        }
        g_line_buf.erase(0, pos);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Install / uninstall
// ─────────────────────────────────────────────────────────────────────────────

static bool install() {
    void* tty_sym = hp::find_symbol("libjvm", hp::syms::tty);
    if (!tty_sym) {
        HP_ERR("_tty not found");
        return false;
    }
    void* stream = *(void**)tty_sym;
    if (!stream) {
        HP_ERR("_tty is null");
        return false;
    }

    void** orig_vptr = *(void***)stream;
    int write_slot =
        hp::find_vtable_slot(HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long));
    if (write_slot < 0) {
        HP_ERR("tty-hijack-ws: could not find defaultStream::write slot");
        return false;
    }
    HP_DBG("stream=%p  vptr=%p  slot[%d]=%p", stream, orig_vptr, write_slot, orig_vptr[write_slot]);

    if (!g_patch.prepare(stream, HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long)))
        return false;
    g_orig_write = (write_fn_t)orig_vptr[write_slot];
    g_patch.patch_slot(write_slot, (void*)hooked_write);
    g_patch.commit(stream);

    HP_INFO("installed (slot %d → hooked_write)", write_slot);
    return true;
}

static void flush_gz() {
    if (!g_log.data || g_log.size == 0) return;
    char path[1200];
    snprintf(path, sizeof(path), "%s/tty_hijack_ws_%d.log.gz", g_logdir, (int)getpid());
    gzFile gz = gzopen(path, "wb9");
    if (!gz) {
        HP_ERR("gzopen failed");
        return;
    }
    gzwrite(gz, g_log.data, (unsigned)g_log.size);
    gzclose(gz);
    HP_INFO("wrote %zu bytes to %s", g_log.size, path);
}

static void uninstall() {
    if (!g_patch.is_active()) return;

    g_server_running = false;

    pthread_mutex_lock(&g_lock);
    g_patch.revert();
    g_orig_write = nullptr;
    pthread_mutex_unlock(&g_lock);

    // Close all WS clients
    {
        // Flush any partial line remaining
        std::lock_guard<std::mutex> lk2(g_line_mutex);
        if (!g_line_buf.empty()) {
            ws_broadcast(g_line_buf.c_str(), g_line_buf.size());
            g_line_buf.clear();
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_ws_mutex);
        for (int fd : g_ws_clients)
            close(fd);
        g_ws_clients.clear();
    }

    flush_gz();
    g_log.destroy();
    HP_INFO("uninstalled");
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI callbacks
// ─────────────────────────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    install();
}
static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// ─────────────────────────────────────────────────────────────────────────────
// Agent entry
// ─────────────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    HP_INFO("loading (pid=%d)", (int)getpid());

    if (options && options[0]) {
        char buf[2048];
        strncpy(buf, options, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        for (char* tok = strtok(buf, ","); tok; tok = strtok(nullptr, ",")) {
            if (strncmp(tok, "port=", 5) == 0)
                g_port = atoi(tok + 5);
            else if (strncmp(tok, "logdir=", 7) == 0)
                strncpy(g_logdir, tok + 7, sizeof(g_logdir) - 1);
            else if (strcmp(tok, "quiet") == 0)
                g_quiet = true;
        }
    }
    HP_INFO("port=%d  logdir='%s'  quiet=%s", g_port, g_logdir, g_quiet ? "yes" : "no");

    if (!g_log.init(256 * 1024)) return JNI_ERR;

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT, nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    // Start HTTP/WS server immediately (before VMInit) so the browser can
    // connect as soon as the JVM starts producing tty output
    g_server_running = true;
    pthread_create(&g_server_thread, nullptr, server_thread, nullptr);
    pthread_detach(g_server_thread);

    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    uninstall();
}
