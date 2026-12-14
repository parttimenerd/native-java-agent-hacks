/*
 * instr_server.h — loopback HTTP control panel for instruction-hooks.
 *
 * A tiny single-threaded web server, bound to 127.0.0.1 only, that renders the
 * instruction list and drives hooks.  It depends solely on the instr_core
 * public API (ih::) — it never touches the dispatch tables directly.
 */
#pragma once

namespace ih {

// Start the control panel on 127.0.0.1:<port> on a background thread.
// Returns false if the socket could not bind.  log_level is passed explicitly
// because hp::g_log_level is a per-translation-unit static.
bool server_start(int port, int log_level);

// Stop the server and join its thread (call on VMDeath).
void server_stop();

// The port passed to server_start (for reporting to callers).
int server_port();

} // namespace ih
