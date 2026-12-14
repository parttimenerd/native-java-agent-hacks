/*
 * instr_server.cpp — loopback HTTP control panel (see instr_server.h).
 *
 * Renders the instruction list and add/remove-hook actions by calling the
 * instr_core public API (ih::).  Knows nothing about dispatch tables, wrapper
 * codegen, JVMTI, or JNI.
 *
 * Endpoints:
 *   GET  /                           HTML table of all instructions (auto-refresh)
 *   GET  /instructions               JSON list
 *   POST /hook?op=<name>&token=<t>   add a print hook, redirect to /
 *   POST /unhook?op=<name>&token=<t> remove a hook, redirect to /
 *
 * Security: every request must carry Host: 127.0.0.1:<port> or localhost:<port>
 * (blocks DNS rebinding); state-changing requests are POST and must also carry
 * the per-process random token embedded in the served page (blocks CSRF).
 *
 * Ownership: server_start binds + listens synchronously and owns the listening
 * fd until server_stop, which sets the stop flag, joins the thread, then closes
 * the fd — the only place it is closed.  The thread poll()s with a short
 * timeout so it notices the flag on every platform.
 */

#include "instr_server.h"
#include "instr_core.h"
#include "../../hotpatch/hotpatch.h" // HP_INFO / HP_ERR / hp::g_log_level

#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <cerrno>
#include <strings.h>
#include <atomic>
#include <string>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#ifdef MSG_NOSIGNAL
static constexpr int kSendFlags = MSG_NOSIGNAL;
#else
static constexpr int kSendFlags = 0; // macOS: SO_NOSIGPIPE set per socket
#endif

static int g_port = 7655;
static int g_listen_fd = -1; // set in server_start, closed in server_stop only
static pthread_t g_thread;
static bool g_thread_started = false;
static std::atomic<bool> g_run{false};
static char g_token[33]; // 32 hex chars, random per process

// ── Token ────────────────────────────────────────────────────────────────────
static bool make_token() {
    unsigned char rnd[16];
    int f = open("/dev/urandom", O_RDONLY);
    if (f < 0) return false;
    size_t got = 0;
    while (got < sizeof rnd) {
        ssize_t r = read(f, rnd + got, sizeof rnd - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(f);
    if (got != sizeof rnd) return false;
    for (size_t i = 0; i < sizeof rnd; i++)
        snprintf(g_token + 2 * i, 3, "%02x", rnd[i]);
    return true;
}

// ── HTTP response helpers ────────────────────────────────────────────────────
static bool send_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, kSendFlags);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

static void http_send(int fd, const char* status, const char* ctype, const std::string& body) {
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\n\r\n",
                     status, ctype, body.size());
    if (n > 0 && send_all(fd, hdr, (size_t)n)) send_all(fd, body.data(), body.size());
}

static void http_redirect(int fd) {
    const char* r = "HTTP/1.1 303 See Other\r\nLocation: /\r\nContent-Length: 0\r\n"
                    "Connection: close\r\n\r\n";
    send_all(fd, r, strlen(r));
}

// Extract query parameter `key` from a query string into out (bounded,
// alnum/'_' only).  Matches whole keys only ("op" does not match "stop").
static bool query_param(const char* q, const char* key, char* out, size_t outsz) {
    size_t kl = strlen(key);
    while (q && *q) {
        if (strncmp(q, key, kl) == 0 && q[kl] == '=') {
            const char* p = q + kl + 1;
            size_t i = 0;
            while (*p && *p != '&' && i + 1 < outsz) {
                char c = *p++;
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_')
                    out[i++] = c;
                else
                    return false;
            }
            out[i] = '\0';
            return i > 0 && (*p == '\0' || *p == '&');
        }
        q = strchr(q, '&');
        if (q) q++;
    }
    return false;
}

// Host header must be 127.0.0.1:<port> or localhost:<port> (case-insensitive name).
static bool host_ok(const char* headers) {
    for (const char* l = strstr(headers, "\r\n"); l; l = strstr(l + 2, "\r\n")) {
        l += 2;
        if (strncasecmp(l, "Host:", 5) != 0) continue;
        const char* v = l + 5;
        while (*v == ' ' || *v == '\t')
            v++;
        const char* e = strstr(v, "\r\n");
        size_t len = e ? (size_t)(e - v) : strlen(v);
        char a[48], b[48];
        int na = snprintf(a, sizeof a, "127.0.0.1:%d", g_port);
        int nb = snprintf(b, sizeof b, "localhost:%d", g_port);
        return (len == (size_t)na && strncmp(v, a, len) == 0) ||
               (len == (size_t)nb && strncasecmp(v, b, len) == 0);
    }
    return false;
}

static bool token_ok(const char* query) {
    char t[sizeof g_token];
    if (!query_param(query, "token", t, sizeof t)) return false;
    unsigned diff = 0; // constant-time compare
    for (size_t i = 0; i < sizeof g_token; i++)
        // NOLINTNEXTLINE(clang-analyzer-core.UndefinedBinaryOperatorResult)
        diff |= (unsigned char)(t[i] ^ g_token[i]);
    return diff == 0;
}

// ── Page rendering (reads only through the ih:: API) ─────────────────────────
static std::string html_page() {
    std::string s;
    s.reserve(64 * 1024);
    s += "<!doctype html><html><head><meta charset=utf-8>"
         "<meta http-equiv=refresh content=2>"
         "<title>instruction-hooks</title><style>"
         "body{font:13px/1.4 monospace;background:#0b0e14;color:#c9d1d9;margin:20px}"
         "h1{font-size:16px}table{border-collapse:collapse;width:100%}"
         "td,th{padding:2px 10px;border-bottom:1px solid #222;text-align:left}"
         "tr.on{background:#12240f}form{margin:0}"
         "button{font:inherit;color:#58a6ff;background:none;border:0;cursor:pointer;padding:0}"
         ".c{color:#f0883e}.n{color:#7ee787}</style></head><body>";
    s += "<h1>instruction-hooks &mdash; template interpreter</h1>";
    s += "<p>Add / remove a <b>print hook</b> on any JVM bytecode instruction. "
         "Interpreter-only (run the target with <code>-Xint</code>). "
         "Auto-refreshes every 2s.</p>";
    if (!ih::hooking_supported())
        s += "<p style='color:#f85149'>Hooking is not supported on this platform; "
             "discovery/counts shown, add is disabled.</p>";
    s += "<table><tr><th>#</th><th>instruction</th><th>codelet</th>"
         "<th>count</th><th>hook</th><th>action</th></tr>";
    char row[512];
    for (int bc = 0; bc < ih::num_codes(); bc++) {
        void* codelet = ih::codelet(bc);
        if (!codelet) continue;
        bool on = ih::is_hooked(bc);
        char act[256];
        snprintf(act, sizeof act,
                 "<form method=post action=\"/%s?op=%s&token=%s\"><button>%s</button></form>",
                 on ? "unhook" : "hook", ih::bc_name(bc), g_token, on ? "remove" : "+ print hook");
        snprintf(row, sizeof row,
                 "<tr class=%s><td>%d</td><td class=n>%s</td><td class=c>%p</td>"
                 "<td>%llu</td><td>%s</td><td>%s</td></tr>",
                 on ? "on" : "off", bc, ih::bc_name(bc), codelet, (unsigned long long)ih::count(bc),
                 on ? "PRINT" : "&mdash;", act);
        s += row;
    }
    s += "</table></body></html>";
    return s;
}

static std::string json_instructions() {
    std::string s = "[";
    char row[256];
    bool first = true;
    for (int bc = 0; bc < ih::num_codes(); bc++) {
        void* codelet = ih::codelet(bc);
        if (!codelet) continue;
        snprintf(row, sizeof row,
                 "%s{\"bc\":%d,\"name\":\"%s\",\"codelet\":\"%p\",\"count\":%llu,\"hooked\":%s}",
                 first ? "" : ",", bc, ih::bc_name(bc), codelet, (unsigned long long)ih::count(bc),
                 ih::is_hooked(bc) ? "true" : "false");
        s += row;
        first = false;
    }
    s += "]";
    return s;
}

// ── Request routing ──────────────────────────────────────────────────────────
static void handle_index(int fd, const char*) {
    http_send(fd, "200 OK", "text/html; charset=utf-8", html_page());
}
static void handle_instructions(int fd, const char*) {
    http_send(fd, "200 OK", "application/json", json_instructions());
}

static void hook_or_unhook(int fd, const char* query, bool hook) {
    char op[64];
    if (!query_param(query, "op", op, sizeof op)) {
        http_send(fd, "400 Bad Request", "text/plain", "missing op\n");
        return;
    }
    int bc = ih::name_to_bc(op);
    if (bc < 0) {
        http_send(fd, "404 Not Found", "text/plain", "unknown op\n");
        return;
    }
    if (hook)
        ih::add_print_hook(bc);
    else
        ih::remove_hook(bc);
    http_redirect(fd);
}
static void handle_hook(int fd, const char* q) {
    hook_or_unhook(fd, q, true);
}
static void handle_unhook(int fd, const char* q) {
    hook_or_unhook(fd, q, false);
}

struct Route {
    const char* method;
    const char* path;
    bool needs_token; // state-changing
    void (*handler)(int fd, const char* query);
};

static const Route kRoutes[] = {
    {"GET", "/", false, handle_index},
    {"GET", "/index.html", false, handle_index},
    {"GET", "/instructions", false, handle_instructions},
    {"POST", "/hook", true, handle_hook},
    {"POST", "/unhook", true, handle_unhook},
};

// Read the request head (up to the blank line) into buf; false on timeout/EOF.
static bool read_head(int fd, char* buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        ssize_t r = recv(fd, buf + n, cap - 1 - n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false; // includes SO_RCVTIMEO expiry
        n += (size_t)r;
        buf[n] = '\0';
        if (strstr(buf, "\r\n\r\n")) return true;
    }
    return false;
}

static void http_handle(int fd) {
    char buf[4096];
    if (!read_head(fd, buf, sizeof buf)) return;

    char* sp1 = strchr(buf, ' ');
    if (!sp1) {
        http_send(fd, "400 Bad Request", "text/plain", "bad request\n");
        return;
    }
    *sp1 = '\0';
    const char* method = buf;
    char* path = sp1 + 1;
    char* sp2 = strchr(path, ' ');
    if (!sp2) {
        http_send(fd, "400 Bad Request", "text/plain", "bad request\n");
        return;
    }
    *sp2 = '\0';
    const char* headers = sp2 + 1;
    char* query = strchr(path, '?');
    if (query) *query++ = '\0';

    if (!host_ok(headers)) {
        http_send(fd, "403 Forbidden", "text/plain", "bad host\n");
        return;
    }

    bool path_known = false;
    for (const Route& r : kRoutes) {
        if (strcmp(path, r.path) != 0) continue;
        path_known = true;
        if (strcmp(method, r.method) != 0) continue;
        if (r.needs_token && !token_ok(query)) {
            http_send(fd, "403 Forbidden", "text/plain", "bad token\n");
            return;
        }
        r.handler(fd, query);
        return;
    }
    if (path_known)
        http_send(fd, "405 Method Not Allowed", "text/plain", "method not allowed\n");
    else
        http_send(fd, "404 Not Found", "text/plain", "not found\n");
}

static void* server_main(void*) {
    while (g_run.load(std::memory_order_acquire)) {
        pollfd p{g_listen_fd, POLLIN, 0};
        int pr = poll(&p, 1, 200); // short timeout: notice g_run on every platform
        if (pr <= 0 || !(p.revents & POLLIN)) continue;
        int c = accept(g_listen_fd, nullptr, nullptr);
        if (c < 0) continue;
        // BSD/macOS children inherit O_NONBLOCK from the listener; we want blocking + timeout.
        fcntl(c, F_SETFL, fcntl(c, F_GETFL, 0) & ~O_NONBLOCK);
        timeval tv{2, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        http_handle(c);
        close(c);
    }
    return nullptr;
}

// ── Public API (instr_server.h) ──────────────────────────────────────────────
namespace ih {

bool server_start(int port, int log_level) {
    hp::g_log_level = log_level;   // this TU's copy (see instr_server.h)
    if (g_run.load()) return true; // already running
    if (port > 0 && port < 65536) g_port = port;
    if (!make_token()) {
        HP_ERR("could not generate panel token");
        return false;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        HP_ERR("socket() failed");
        return false;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof opt);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1 only
    addr.sin_port = htons((uint16_t)g_port);
    if (bind(fd, (sockaddr*)&addr, sizeof addr) != 0) {
        HP_ERR("bind(port=%d) failed", g_port);
        close(fd);
        return false;
    }
    if (listen(fd, 16) != 0) {
        HP_ERR("listen() failed");
        close(fd);
        return false;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);

    g_listen_fd = fd;
    g_run.store(true, std::memory_order_release);
    if (pthread_create(&g_thread, nullptr, server_main, nullptr) != 0) {
        HP_ERR("could not start HTTP server thread");
        g_run.store(false);
        close(fd);
        g_listen_fd = -1;
        return false;
    }
    g_thread_started = true;
    HP_INFO("control panel: http://127.0.0.1:%d/", g_port);
    return true;
}

void server_stop() {
    if (!g_thread_started) return;
    g_run.store(false, std::memory_order_release);
    pthread_join(g_thread, nullptr);
    g_thread_started = false;
    close(g_listen_fd); // sole close site (besides start-failure paths)
    g_listen_fd = -1;
}

int server_port() {
    return g_port;
}

} // namespace ih
