/*
 * http_server.cpp — see http_server.h.
 *
 * Deliberately small and defensive: the request head is capped at 8 KB, the
 * body at 4 KB, every connection gets a 1 s receive/send timeout, and a client
 * that disconnects mid-request is simply dropped. Remote input can therefore
 * never block the server for long or overrun a buffer.
 */

#include "http_server.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef MSG_NOSIGNAL
static constexpr int kSendFlags = MSG_NOSIGNAL;
#else
static constexpr int kSendFlags = 0; // macOS: SO_NOSIGPIPE is set per socket instead
#endif

namespace ml {
namespace {

constexpr size_t kMaxHead = 8192;
constexpr size_t kMaxBody = 4096;
constexpr int kMaxServers = 4; // the agent may be loaded more than once (one port each)

struct Server {
    int port = 0;
    int fd = -1;
    HttpHandler handler = nullptr;
    pthread_t thread{};
};

Server g_servers[kMaxServers];
int g_num_servers = 0; // only touched from Agent_OnLoad / cleanup (single-threaded)
std::atomic<bool> g_running{false};

const char* reason(int status) {
    switch (status) {
    case 200:
        return "OK";
    case 204:
        return "No Content";
    case 400:
        return "Bad Request";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 413:
        return "Payload Too Large";
    case 431:
        return "Request Header Fields Too Large";
    default:
        return "Error";
    }
}

bool send_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, kSendFlags);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

void send_response(int fd, const HttpResponse& r) {
    char head[256];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Connection: close\r\n\r\n",
                     r.status, reason(r.status), r.content_type, r.body.size());
    if (n > 0 && send_all(fd, head, (size_t)n)) send_all(fd, r.body.data(), r.body.size());
}

void send_error(int fd, int status, const char* msg) {
    HttpResponse r;
    r.status = status;
    r.body = msg;
    send_response(fd, r);
}

// recv() that retries on EINTR. <= 0 means EOF, error or SO_RCVTIMEO expiry.
ssize_t recv_some(int fd, char* p, size_t n) {
    for (;;) {
        ssize_t r = recv(fd, p, n, 0);
        if (r < 0 && errno == EINTR) continue;
        return r;
    }
}

// Value of header `name` (case-insensitive) within the header block, or "".
std::string header_value(const char* headers, const char* name) {
    size_t nl = strlen(name);
    for (const char* line = headers; *line;) {
        const char* eol = strstr(line, "\r\n");
        size_t len = eol ? (size_t)(eol - line) : strlen(line);
        if (len > nl && strncasecmp(line, name, nl) == 0 && line[nl] == ':') {
            const char* v = line + nl + 1;
            while (*v == ' ' || *v == '\t')
                v++;
            return std::string(v, (size_t)(line + len - v));
        }
        if (!eol) break;
        line = eol + 2;
    }
    return "";
}

// Read and dispatch one request on a connected socket.
void handle_connection(int fd, int port, HttpHandler handler) {
    char buf[kMaxHead + kMaxBody + 1];
    size_t n = 0;
    char* head_end = nullptr;
    while (!head_end) {
        if (n == kMaxHead) return send_error(fd, 431, "request head too large\n");
        ssize_t r = recv_some(fd, buf + n, kMaxHead - n);
        if (r <= 0) {
            if (n > 0) send_error(fd, 400, "incomplete request\n");
            return; // n == 0: client connected and left without a byte
        }
        n += (size_t)r;
        buf[n] = '\0';
        head_end = strstr(buf, "\r\n\r\n");
    }
    *head_end = '\0';
    char* body = head_end + 4;
    size_t have_body = n - (size_t)(body - buf);

    // Request line: METHOD SP PATH[?query] SP VERSION
    char* sp1 = strchr(buf, ' ');
    char* sp2 = sp1 ? strchr(sp1 + 1, ' ') : nullptr;
    char* eol = strstr(buf, "\r\n");
    if (!sp1 || !sp2 || (eol && sp2 > eol)) return send_error(fd, 400, "bad request line\n");
    HttpRequest req;
    req.method.assign(buf, (size_t)(sp1 - buf));
    req.path.assign(sp1 + 1, (size_t)(sp2 - sp1 - 1));
    size_t q = req.path.find('?');
    if (q != std::string::npos) req.path.resize(q);
    const char* headers = eol ? eol + 2 : "";
    req.origin = header_value(headers, "Origin");

    // Body: exactly Content-Length bytes when given, else whatever arrived
    // together with the head (lenient, for hand-written clients).
    std::string cl = header_value(headers, "Content-Length");
    size_t want = have_body;
    if (!cl.empty()) {
        char* end = nullptr;
        errno = 0;
        long long v = strtoll(cl.c_str(), &end, 10);
        if (errno || end == cl.c_str() || *end || v < 0) return send_error(fd, 400, "bad length\n");
        if ((unsigned long long)v > kMaxBody) return send_error(fd, 413, "body too large\n");
        want = (size_t)v;
    }
    if (have_body > kMaxBody) return send_error(fd, 413, "body too large\n");
    while (have_body < want) {
        ssize_t r = recv_some(fd, body + have_body, want - have_body);
        if (r <= 0) return send_error(fd, 400, "incomplete body\n");
        have_body += (size_t)r;
    }
    req.body.assign(body, want);

    HttpResponse resp;
    handler(port, req, &resp);
    send_response(fd, resp);
}

// Close without losing the response: if the client is still sending (e.g. an
// oversized request we refused early), a plain close() would turn into a TCP
// RST that can discard the reply. Half-close, drain briefly, then close.
void linger_close(int fd) {
    shutdown(fd, SHUT_WR);
    timeval tv{0, 200 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char sink[4096];
    for (size_t drained = 0; drained < 64 * 1024;) {
        ssize_t r = recv_some(fd, sink, sizeof sink);
        if (r <= 0) break;
        drained += (size_t)r;
    }
    close(fd);
}

void* server_main(void* arg) {
    const Server* s = (const Server*)arg;
    while (g_running.load(std::memory_order_acquire)) {
        pollfd p{s->fd, POLLIN, 0};
        // Short timeout so http_stop_all() never waits long for the join.
        if (poll(&p, 1, 200) <= 0 || !(p.revents & POLLIN)) continue;
        int c = accept(s->fd, nullptr, nullptr);
        if (c < 0) continue;
        // BSD/macOS children inherit O_NONBLOCK from the listener; we want
        // blocking reads bounded by a timeout instead.
        fcntl(c, F_SETFL, fcntl(c, F_GETFL, 0) & ~O_NONBLOCK);
        timeval tv{1, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        handle_connection(c, s->port, s->handler);
        linger_close(c);
    }
    return nullptr;
}

} // namespace

bool http_start(int port, HttpHandler handler) {
    if (g_num_servers == kMaxServers) {
        fprintf(stderr, "math_live: too many HTTP servers (max %d)\n", kMaxServers);
        return false;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("math_live: socket");
        return false;
    }
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // never reachable from the network
    if (bind(fd, (sockaddr*)&addr, sizeof addr) != 0 || listen(fd, 16) != 0) {
        fprintf(stderr, "math_live: cannot listen on 127.0.0.1:%d: %s\n", port, strerror(errno));
        close(fd);
        return false;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);

    Server& s = g_servers[g_num_servers];
    s.port = port;
    s.fd = fd;
    s.handler = handler;
    g_running.store(true, std::memory_order_release);
    if (pthread_create(&s.thread, nullptr, server_main, &s) != 0) {
        fprintf(stderr, "math_live: cannot start HTTP thread\n");
        close(fd);
        s.fd = -1;
        return false;
    }
    g_num_servers++;
    fprintf(stderr, "math_live: HTTP server on http://localhost:%d\n", port);
    return true;
}

void http_stop_all() {
    g_running.store(false, std::memory_order_release);
    for (int i = 0; i < g_num_servers; i++) {
        pthread_join(g_servers[i].thread, nullptr);
        close(g_servers[i].fd);
        g_servers[i].fd = -1;
    }
    g_num_servers = 0;
}

} // namespace ml
