/*
 * http_server.h — minimal loopback HTTP/1.1 server for the math-live UI.
 *
 * One background thread per listening port accepts connections one at a time,
 * reads a single request (head + Content-Length body, bounded and with a
 * receive timeout), hands it to the handler and closes the connection.
 * Knows nothing about Math or HotSpot.
 */
#pragma once

#include <string>

namespace ml {

struct HttpRequest {
    std::string method; // "GET", "POST", ...
    std::string path;   // without the query string
    std::string origin; // value of the Origin header, "" if absent
    std::string body;
};

struct HttpResponse {
    int status = 200;
    const char* content_type = "text/plain";
    std::string body;
};

using HttpHandler = void (*)(int port, const HttpRequest& req, HttpResponse* resp);

// Bind 127.0.0.1:<port> and serve on a background thread. Returns false (and
// logs why) if the port cannot be bound.
bool http_start(int port, HttpHandler handler);

// Stop every server thread started by http_start and join it.
void http_stop_all();

} // namespace ml
