#!/usr/bin/env python3
"""check_headless.py — self-contained, non-interactive check for math-live.

The interactive check (`make test`) needs a browser (Playwright) and a manually
started REPL. This driver is the self-contained alternative required by the
repo rule that every agent exposes a `check` target:

  Phase 1 (REPL smoke):
    Run MathCalc WITHOUT the agent over a pipe. `min(3, 7)` must print "= 3"
    and the REPL must exit cleanly on `exit`.

  Phase 2 (agent interception):
    Run MathCalc WITH libmath_live.dylib attached in the background, wait for
    the REPL banner (JLine fully initialized), then override Math.random to a
    fixed value via POST /control {"method":"setRandomOverride","enabled":true,
    "value":0.42} and require `random()` to print "= 0.420000", proving the
    Method* stub intercepted the call. Math.random is used instead of
    Math.min/max/abs/floor here because JLine itself calls those for terminal
    geometry — a mode-1 "return 0" patch breaks its own rendering. Afterwards
    `exit` and the JVM must shut down cleanly.

The REPL is driven over pipes from a reader thread (JLine misbehaves on FIFOs,
so a plain pipe with queued line reading is used throughout). Exits 0 and
prints "PASS: math-live" on success; prints FAIL plus captured output and
exits 1 otherwise.
"""

import json
import queue
import socket
import subprocess
import sys
import threading
import time

PORT = 7654
TIMEOUT_S = 30


def fail(msg, captured=b""):
    if captured:
        sys.stdout.write(captured.decode(errors="replace"))
    print(f"FAIL: math-live — {msg}")
    sys.exit(1)


def read_until(lines_q, predicate, timeout, name):
    """Collect lines from the queue until `predicate` matches; returns text."""
    buf = []
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            line = lines_q.get(timeout=max(0.05, deadline - time.monotonic()))
        except queue.Empty:
            break
        buf.append(line)
        if predicate(line):
            return b"".join(buf)
    fail(f"timeout waiting for {name}", b"".join(buf))


def main():
    jar, dylib = sys.argv[1], sys.argv[2]

    # ── Phase 1: REPL smoke, no agent ────────────────────────────────────────
    smoke = subprocess.run(
        ["java", "-jar", jar],
        input=b"min(3, 7)\nexit\n",
        capture_output=True,
        timeout=TIMEOUT_S,
    )
    out = smoke.stdout + smoke.stderr
    if b"= 3" not in out or b"bye" not in out or smoke.returncode != 0:
        fail(f"REPL smoke: expected '= 3' and clean exit (rc={smoke.returncode})", out)

    # ── Phase 2: interception via HTTP control + REPL ────────────────────────
    # Preflight: the agent binds its HTTP server to PORT at load. Fail fast
    # with an actionable message if a stale MathCalc (or anything else) is
    # already holding it, instead of surfacing later as a REPL timeout.
    try:
        with socket.create_connection(("localhost", PORT), timeout=1):
            fail(f"port {PORT} already in use — kill the stale MathCalc JVM "
                 "holding it, then rerun", b"")
    except (ConnectionRefusedError, TimeoutError, OSError):
        pass  # port free, as expected
    proc = subprocess.Popen(
        ["java", f"-agentpath:{dylib}", "-jar", jar],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    lines_q = queue.Queue()

    def reader():
        for chunk in iter(proc.stdout.readline, b""):
            lines_q.put(chunk)

    threading.Thread(target=reader, daemon=True).start()

    captured = []
    try:
        # Wait for the REPL banner — by then JLine's terminal is fully
        # initialized, so overriding Math.random can't corrupt its startup.
        captured.append(
            read_until(
                lines_q,
                lambda l: b"math-live calculator" in l,
                TIMEOUT_S,
                "REPL banner (port already in use? agent failed to load?)",
            )
        )
        # On non-aarch64 hosts the agent logs a skip message and does nothing.
        if b"aarch64-only agent" in captured[0]:
            proc.stdin.write(b"exit\n")
            proc.stdin.flush()
            proc.wait(timeout=TIMEOUT_S)
            print("PASS: math-live (skipped: aarch64-only agent on this arch)")
            return

        # Sanity: the agent must actually have patched Math.random.
        if b"patched Math.random" not in captured[0]:
            fail("agent did not patch Math.random", captured[0])

        # Raw-socket POST with one send: the agent's HTTP server reads the
        # request in a single recv(). http.client splits headers/body into two
        # sends, and if the trailing bytes arrive after that recv, the server's
        # close() RSTs the connection mid-response (curl gets lucky; our read
        # of the reply does not).
        body = b'{"method":"setRandomOverride","enabled":true,"value":0.42}'
        request = (
            b"POST /control HTTP/1.1\r\nHost: localhost\r\n"
            + b"Content-Type: application/json\r\n"
            + f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode()
            + body
        )
        with socket.create_connection(("localhost", PORT), timeout=TIMEOUT_S) as sock:
            sock.sendall(request)
            reply = b""
            while True:
                chunk = sock.recv(4096)
                if not chunk:
                    break
                reply += chunk
        if b"\r\n\r\n" not in reply:
            fail(f"malformed /control reply: {reply!r}", b"")
        body_obj = json.loads(reply.split(b"\r\n\r\n", 1)[1])
        if body_obj.get("ok") is not True:
            fail(f"/control rejected setRandomOverride: {body_obj}", b"")

        # Send the expression (piped input is buffered, so no need to wait for
        # the prompt); the patched Math.random must now return 0.42. The REPL
        # formats with printf's locale decimal separator (',' in e.g. de_DE),
        # so accept either.
        proc.stdin.write(b"random()\nexit\n")
        proc.stdin.flush()
        captured.append(
            read_until(
                lines_q,
                lambda l: b"= 0.420000" in l or b"= 0,420000" in l,
                TIMEOUT_S,
                "'= 0.420000'",
            )
        )

        rc = proc.wait(timeout=TIMEOUT_S)
        time.sleep(0.1)  # let the reader thread flush trailing lines
        rest = []
        while True:
            try:
                rest.append(lines_q.get_nowait())
            except queue.Empty:
                break
        captured.append(b"".join(rest))
        if rc != 0:
            fail("JVM did not exit cleanly after `exit`", b"".join(captured))
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    print("PASS: math-live")


if __name__ == "__main__":
    main()
