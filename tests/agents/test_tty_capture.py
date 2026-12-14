"""tty-capture: tty_compressor (gzip file), tty_ws (WebSocket + gz backup) and
tty_jfr (JFR events).

Every JVM runs with cwd=tmp_path so capture files never land in the source
tree; servers bind a free port so parallel runs do not collide. The tests
follow the workflows documented in tty-capture/README.md.
"""
import base64
import gzip
import hashlib
import os
import re
import signal
import socket
import subprocess
import time

import pytest

from conftest import (REPO, agent, agent_cp, assert_no_crash, run, stop,
                      wait_for_port, write_sleeper)

_DIR = "tty-capture"
COMPRESSOR = agent(_DIR, lib="tty_compressor")
WS = agent(_DIR, lib="tty_ws")
JFR = agent(_DIR, lib="tty_jfr")
CP = ["-cp", agent_cp(_DIR)]

# One whole PrintCompilation line: "<ms> <id> <flags> <tier> <klass>::<method> ..."
_COMPILE_LINE = re.compile(r"^\s*\d+\s+\d+\s.*\S+::\S+.*(\(\d+ bytes\)|\(native\))")


def _console_compile_lines(out):
    return [l for l in out.splitlines() if _COMPILE_LINE.match(l)]


def _assert_console_silenced(out, captured_text):
    """skip_original_write: the hook is reverted at VMDeath, so compiler threads
    still finishing at exit may print a few lines normally. Everything before
    that must be silent."""
    leaked = _console_compile_lines(out)
    captured = [l for l in captured_text.splitlines() if _COMPILE_LINE.match(l)]
    assert captured, "nothing captured"
    assert len(leaked) <= max(3, len(captured) // 20), \
        f"{len(leaked)} compile lines reached the console:\n{leaked[:10]}"


def _java(tmp_path, agent_spec, *jvm_args, main="Test", timeout=90):
    """java -agentpath:<agent_spec> <jvm_args> -cp build <main>, cwd=tmp_path."""
    return run(["java", f"-agentpath:{agent_spec}", *jvm_args, *CP, main],
               cwd=tmp_path, timeout=timeout)


def _captures(directory):
    return sorted(directory.glob("log_file_*.gz"))


def _only_capture(directory, out=""):
    gz = _captures(directory)
    assert len(gz) == 1, f"expected exactly one log_file_*.gz in {directory}, got {gz}:\n{out}"
    return gzip.decompress(gz[0].read_bytes()).decode(errors="replace")


def _free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def _popen(tmp_path, *java_args):
    """Start a background JVM whose output goes to <tmp_path>/jvm.log. (Not a
    pipe: nobody drains it while the JVM runs, and a full pipe blocks every
    tty write — and with it the JVM.)"""
    log = tmp_path / "jvm.log"
    with open(log, "w") as f:
        proc = subprocess.Popen(["java", *java_args], stdout=f, stderr=subprocess.STDOUT,
                                cwd=tmp_path)
    proc.log_path = log
    return proc


def _stop(proc, timeout=20):
    """SIGTERM the JVM (kill after `timeout`), return its output."""
    stop(proc, timeout=timeout)
    return proc.log_path.read_text(errors="replace")


def _jfr_events(recording):
    """`jfr print --events me.bechberger.TtyLog` → list of {level, area, message}."""
    r = subprocess.run(["jfr", "print", "--events", "me.bechberger.TtyLog", str(recording)],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    events = []
    for block in r.stdout.split("me.bechberger.TtyLog {")[1:]:
        fields = dict(re.findall(r'^\s*(level|area|message) = "(.*)"\s*$', block, re.M))
        events.append(fields)
    return events


# ── tty_compressor ───────────────────────────────────────────────────────────


def test_compressor_capture_equals_console_output(tmp_path):
    """The documented quick start: every PrintCompilation line the JVM prints
    also lands, verbatim, in a valid gzip in the working directory."""
    r = subprocess.run(["java", f"-agentpath:{COMPRESSOR}", "-XX:+PrintCompilation", *CP,
                        "Test"], capture_output=True, text=True, cwd=tmp_path, timeout=90)
    assert r.returncode == 0, r.stdout + r.stderr
    console = _console_compile_lines(r.stdout)
    assert len(console) > 10, f"too few PrintCompilation lines on the console:\n{r.stdout}"
    captured = _only_capture(tmp_path)
    # Compare the matched compile-line prefix: System.out text can be glued to
    # the end of a console line (both share stdout).
    missing = [l for l in console if _COMPILE_LINE.match(l).group(0) not in captured]
    assert not missing, f"{len(missing)} console lines missing from the capture: {missing[:5]}"


def test_compressor_verbose_reports_file_and_revert(tmp_path):
    out, code = _java(tmp_path, f"{COMPRESSOR}=verbose", "-XX:+PrintCompilation")
    assert code == 0, out
    gz = _captures(tmp_path)
    assert len(gz) == 1, out
    assert re.match(r"log_file_\d{8}_\d{6}_\d+\.gz$", gz[0].name), gz[0].name
    assert f"bytes → {gz[0].resolve()}" in out, out  # exit status line names the file
    assert re.search(r"\[tty-compressor\] captured [1-9]\d* write\(s\), [1-9]\d* bytes raw", out), out
    assert "[tty-compressor] patch reverted and log closed" in out, out


def test_compressor_prints_startup_and_exit_line_by_default(tmp_path):
    out, code = _java(tmp_path, COMPRESSOR, "-XX:+PrintCompilation")
    assert code == 0, out
    gz = _captures(tmp_path)[0].resolve()
    lines = [l for l in out.splitlines() if l.startswith("tty-capture[compressor]:")]
    assert len(lines) == 2, f"expected exactly one startup and one exit line: {lines}"
    assert re.fullmatch(r"tty-capture\[compressor\]: capturing tty → .*log_file_\d{8}_\d{6}_\d+\.gz",
                        lines[0]), lines[0]
    m = re.fullmatch(r"tty-capture\[compressor\]: captured (\d+) lines / (\d+) bytes → (.*)", lines[1])
    assert m and int(m.group(1)) > 10 and int(m.group(2)) > 100, lines[1]
    assert os.path.realpath(m.group(3)) == str(gz), lines[1]
    assert "[tty-compressor]" not in out, "default run must not print verbose detail"


def test_compressor_quiet_suppresses_status_lines(tmp_path):
    out, code = _java(tmp_path, f"{COMPRESSOR}=quiet", "-XX:+PrintCompilation")
    assert code == 0, out
    assert "tty-capture[" not in out, out[-500:]
    assert len(_captures(tmp_path)) == 1


def test_compressor_skip_original_write_silences_console_only(tmp_path):
    out, code = _java(tmp_path, f"{COMPRESSOR}=skip_original_write", "-XX:+PrintCompilation")
    assert code == 0, out
    assert "sum=" in out, "System.out is not tty and must still be printed"
    _assert_console_silenced(out, _only_capture(tmp_path))


def test_compressor_no_tty_output_leaves_no_file(tmp_path):
    out, code = _java(tmp_path, COMPRESSOR)  # no PrintCompilation → nothing on tty
    assert code == 0, out
    assert not _captures(tmp_path), "an empty capture must not leave a file behind"


@pytest.mark.parametrize("option,where", [
    ("path={tmp}/exact.gz", "exact.gz"),
    ("file={tmp}/alias.gz", "alias.gz"),
    ("logdir={tmp}/logs", "logs/"),
    ("path={tmp}/logs", "logs/"),  # path= without .gz is a directory
])
def test_compressor_output_location_options(tmp_path, option, where):
    (tmp_path / "logs").mkdir()
    cwd = tmp_path / "cwd"
    cwd.mkdir()
    out, code = _java(cwd, f"{COMPRESSOR}={option.format(tmp=tmp_path)}", "-XX:+PrintCompilation")
    assert code == 0, out
    assert not _captures(cwd), "capture must go to the configured location, not the cwd"
    if where.endswith("/"):
        text = _only_capture(tmp_path / where.rstrip("/"), out)
    else:
        text = gzip.decompress((tmp_path / where).read_bytes()).decode()
    assert "::" in text


@pytest.mark.parametrize("option,needle", [
    ("logdr=/tmp", "unknown option 'logdr=/tmp'"),
    ("typo", "unknown option 'typo'"),
    ("logdir=", "logdir= needs a directory"),
    ("path=", "path=/file= needs a value"),
    ("port=7655", "option not supported by this agent 'port=7655'"),
])
def test_compressor_bad_options_fail_startup_with_message(tmp_path, option, needle):
    out, code = _java(tmp_path, f"{COMPRESSOR}={option}")
    assert code != 0, f"{option!r} was accepted:\n{out}"
    assert needle in out, f"expected {needle!r}:\n{out}"
    assert "options: logdir=" in out, "error should list the valid options"
    assert_no_crash(out, 1, option)


def test_compressor_nonexistent_logdir_fails_startup(tmp_path):
    missing = tmp_path / "no_such_dir"
    out, code = _java(tmp_path, f"{COMPRESSOR}=logdir={missing}", "-XX:+PrintCompilation")
    assert code != 0, f"expected startup failure:\n{out}"
    assert f"could not open '{missing}" in out, out
    assert not missing.exists(), "the agent must not create the directory"
    assert_no_crash(out, 1, "nonexistent logdir")


def test_compressor_oversized_logdir_does_not_crash(tmp_path):
    """A path longer than PATH_MAX cannot be opened: clean startup failure."""
    out, code = _java(tmp_path, f"{COMPRESSOR}=logdir=/tmp/{'d' * 1200}", "-XX:+PrintCompilation")
    assert code != 0, out
    assert "could not open" in out, out
    assert_no_crash(out, 1, "oversized logdir")


def test_compressor_capture_ul_includes_xlog_gc(tmp_path):
    """-Xlog:gc goes through Unified Logging, not tty: captured only with capture_ul."""
    out, code = _java(tmp_path, f"{COMPRESSOR}=capture_ul", "-Xlog:gc", main="GcLogTest")
    assert code == 0, out
    text = _only_capture(tmp_path, out)
    assert re.search(r"^\[[\d.,]+s\]\[info\]\[gc\] GC\(\d+\) Pause", text, re.M), \
        f"GC lines not captured (decorated): {text[:300]!r}"
    glued = [l for l in text.splitlines() if l.count("GC(") > 1]
    assert not glued, f"UL messages must be one per line in the capture: {glued[:3]}"


def test_compressor_capture_ul_lines_carry_console_decorations(tmp_path):
    """The gz holds what a console user sees: [uptime][level][tags] <message>,
    including multi-tag lines. Without capture_ul decorations never appear."""
    out, code = _java(tmp_path, f"{COMPRESSOR}=capture_ul,quiet", "-Xlog:gc,gc+heap=debug",
                      main="GcLogTest")
    assert code == 0, out
    text = _only_capture(tmp_path, out)
    assert re.search(r"^\[\d+[.,]\d+s\]\[info\s*\]\[gc\s*\] GC\(\d+\) Pause", text, re.M), text[:400]
    assert re.search(r"^\[\d+[.,]\d+s\]\[debug\s*\]\[gc,heap\s*\] ", text, re.M), \
        f"multi-tag decoration missing: {text[:600]!r}"
    # the console shows the same decorated lines (it additionally pads the columns)
    console = [l for l in out.splitlines() if "GC(" in l and "Pause" in l]
    assert console and all(re.match(r"\[\d+[.,]\d+s\]\[info", l) for l in console), out[:500]


def test_compressor_without_capture_ul_ignores_xlog(tmp_path):
    out, code = _java(tmp_path, COMPRESSOR, "-Xlog:gc", main="GcLogTest")
    assert code == 0, out
    for gz in _captures(tmp_path):
        assert "GC(" not in gzip.decompress(gz.read_bytes()).decode(errors="replace")


def test_compressor_sigterm_flushes_capture(tmp_path):
    """SIGTERM runs the normal shutdown path (VMDeath): the capture is flushed.
    SIGQUIT prints a thread dump through tty, which fills the buffer."""
    proc = _popen(tmp_path, f"-agentpath:{COMPRESSOR}", str(write_sleeper(tmp_path)))
    time.sleep(3)
    assert proc.poll() is None, f"JVM died early (rc={proc.returncode})"
    proc.send_signal(signal.SIGQUIT)
    time.sleep(1.5)
    assert proc.poll() is None, "JVM died on SIGQUIT"
    proc.send_signal(signal.SIGTERM)
    proc.wait(timeout=30)
    out = proc.log_path.read_text(errors="replace")
    assert proc.returncode == 143, f"rc={proc.returncode}:\n{out}"
    assert "A fatal error has been detected" not in out, out
    assert "Full thread dump" in _only_capture(tmp_path, out)


def test_compressor_dynamic_attach_via_jcmd(tmp_path):
    """Documented: jcmd <pid> JVMTI.agent_load <lib> <options> into a running JVM."""
    logs = tmp_path / "logs"
    logs.mkdir()
    proc = _popen(tmp_path, "-XX:+EnableDynamicAgentLoading", str(write_sleeper(tmp_path)))
    try:
        time.sleep(2)
        assert proc.poll() is None
        # jcmd splits "k=v" itself: the options need an extra pair of quotes.
        out, code = run(["jcmd", str(proc.pid), "JVMTI.agent_load", COMPRESSOR,
                         f'"logdir={logs},verbose"'], timeout=60)
        assert code == 0 and "return code: 0" in out, f"attach failed:\n{out}"
        proc.send_signal(signal.SIGQUIT)  # thread dump through the now-hooked tty
        time.sleep(1.5)
    finally:
        out = _stop(proc)
    assert "Full thread dump" in _only_capture(logs, out)
    assert "[tty-compressor] patch reverted and log closed" in out, out


def test_compressor_dynamic_attach_unquoted_options_explain_quoting(tmp_path):
    """Without the extra quotes jcmd hands the agent just "logdir": the error
    must say how to fix the command line."""
    proc = _popen(tmp_path, "-XX:+EnableDynamicAgentLoading", str(write_sleeper(tmp_path)))
    try:
        time.sleep(2)
        out, _ = run(["jcmd", str(proc.pid), "JVMTI.agent_load", COMPRESSOR,
                      f"logdir={tmp_path}"], timeout=60)
        assert "return code: -1" in out, out
        time.sleep(0.5)
        assert proc.poll() is None, "a failed attach must not kill the JVM"
    finally:
        log = _stop(proc)
    assert "missing '=<value>'" in log and "extra pair of quotes" in log, log[-1500:]


def test_compressor_loaded_twice_does_not_crash(tmp_path):
    """-agentpath twice with the same library: one copy is loaded, the second
    Agent_OnLoad is ignored with a message, and capturing works normally."""
    write_sleeper(tmp_path)
    spec = f"-agentpath:{COMPRESSOR}=logdir={tmp_path}"
    proc = _popen(tmp_path, spec, spec, "Sleeper.java")
    try:
        time.sleep(2)
        assert proc.poll() is None, "double-loaded JVM died at startup"
        proc.send_signal(signal.SIGQUIT)
        time.sleep(1)
        assert proc.poll() is None, "JVM died after SIGQUIT"
    finally:
        out = _stop(proc)
    assert "already loaded in this JVM" in out, out[-2000:]
    assert "hs_err" not in out and not list(tmp_path.glob("hs_err_pid*")), out[-2000:]
    assert "Full thread dump" in _only_capture(tmp_path, out)


# ── tty_ws ───────────────────────────────────────────────────────────────────


def _ws_connect(port):
    """Minimal RFC 6455 client: handshake (verifying Sec-WebSocket-Accept) and
    return the connected socket."""
    key = base64.b64encode(os.urandom(16)).decode()
    s = socket.create_connection(("127.0.0.1", port), timeout=5)
    s.sendall((f"GET /ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
               f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
               f"Sec-WebSocket-Version: 13\r\n\r\n").encode())
    resp = b""
    while b"\r\n\r\n" not in resp:
        chunk = s.recv(4096)
        assert chunk, f"server closed during handshake: {resp!r}"
        resp += chunk
    head = resp.split(b"\r\n\r\n")[0].decode()
    assert head.startswith("HTTP/1.1 101"), head
    want = base64.b64encode(hashlib.sha1(
        (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
    assert f"Sec-WebSocket-Accept: {want}" in head, head
    return s


def _ws_read_text(sock, deadline_s):
    """Read unmasked server text frames until `deadline_s` passes; return the text."""
    buf, text = b"", []
    sock.settimeout(0.5)
    end = time.time() + deadline_s
    while time.time() < end:
        try:
            chunk = sock.recv(65536)
        except socket.timeout:
            continue
        if not chunk:
            break
        buf += chunk
        while len(buf) >= 2:
            assert buf[0] == 0x81, f"expected a FIN text frame, got 0x{buf[0]:02x}"
            n, off = buf[1] & 0x7F, 2
            if n == 126:
                if len(buf) < 4:
                    break
                n, off = int.from_bytes(buf[2:4], "big"), 4
            elif n == 127:
                if len(buf) < 10:
                    break
                n, off = int.from_bytes(buf[2:10], "big"), 10
            if len(buf) < off + n:
                break
            text.append(buf[off:off + n].decode(errors="replace"))
            buf = buf[off + n:]
        if "Full thread dump" in "".join(text) and "JNI global refs" in "".join(text):
            break
    return "".join(text)


def test_ws_streams_tty_lines_to_websocket_client(tmp_path):
    """Documented workflow: connect to ws://localhost:<port>/ws and watch tty
    output live. A SIGQUIT thread dump must arrive as frames, and the same text
    must be in the gz backup after exit."""
    port = _free_port()
    proc = _popen(tmp_path, f"-agentpath:{WS}=port={port},verbose", str(write_sleeper(tmp_path)))
    try:
        wait_for_port(proc, port)
        sock = _ws_connect(port)
        time.sleep(0.3)
        proc.send_signal(signal.SIGQUIT)
        streamed = _ws_read_text(sock, deadline_s=15)
        sock.close()
        assert "Full thread dump" in streamed, f"thread dump not streamed: {streamed[:500]!r}"
        assert "JNI global refs" in streamed, "end of the thread dump not streamed"
    finally:
        out = _stop(proc)
    assert f"HTTP+WS server on http://localhost:{port}" in out, out
    assert f"tty-capture[ws]: streaming on http://127.0.0.1:{port}" in out, out
    assert re.search(r"\[tty-ws\] closed  captured=[1-9]\d* writes", out), out
    assert "Full thread dump" in _only_capture(tmp_path, out)


def _non_loopback_ip():
    """A local non-loopback IPv4 address (no packets are sent), or None."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9))  # TEST-NET-1: only picks the outgoing interface
        ip = s.getsockname()[0]
    except OSError:
        return None
    finally:
        s.close()
    return None if ip.startswith("127.") or ip == "0.0.0.0" else ip


def _can_connect(host, port):
    try:
        socket.create_connection((host, port), timeout=2).close()
        return True
    except OSError:
        return False


def test_ws_listens_on_loopback_only_by_default(tmp_path):
    """Security: the unauthenticated stream must not be reachable from the
    network unless bind= says so."""
    port = _free_port()
    proc = _popen(tmp_path, f"-agentpath:{WS}=port={port}", str(write_sleeper(tmp_path)))
    try:
        wait_for_port(proc, port)
        assert _can_connect("127.0.0.1", port)
        ip = _non_loopback_ip()
        if ip is None:
            pytest.skip("no non-loopback IPv4 interface to probe")
        assert not _can_connect(ip, port), f"default bind is reachable on {ip}:{port}"
    finally:
        out = _stop(proc)
    assert f"tty-capture[ws]: streaming on http://127.0.0.1:{port} " in out, out


def test_ws_bind_all_interfaces_is_opt_in(tmp_path):
    port = _free_port()
    proc = _popen(tmp_path, f"-agentpath:{WS}=port={port},bind=0.0.0.0", str(write_sleeper(tmp_path)))
    try:
        wait_for_port(proc, port)
        ip = _non_loopback_ip()
        if ip is None:
            pytest.skip("no non-loopback IPv4 interface to probe")
        assert _can_connect(ip, port), f"bind=0.0.0.0 not reachable on {ip}:{port}"
    finally:
        out = _stop(proc)
    assert f"streaming on http://0.0.0.0:{port} " in out, out


@pytest.mark.parametrize("value", ["bad", "999.1.1.1", "", "::1", "localhost", "1.2.3"])
def test_ws_bad_bind_fails_startup_with_message(tmp_path, value):
    out, code = _java(tmp_path, f"{WS}=port={_free_port()},bind={value}")
    assert code != 0, f"bind={value!r} accepted:\n{out}"
    assert f"bind must be an IPv4 address such as 127.0.0.1 or 0.0.0.0 'bind={value}'" in out, out
    assert "bind=<ipv4 address>" in out, "error should list the valid options"
    assert_no_crash(out, 1, f"bind={value}")


def test_bind_is_rejected_by_agents_without_a_server(tmp_path):
    for lib in (COMPRESSOR, JFR):
        out, code = _java(tmp_path, f"{lib}=bind=127.0.0.1")
        assert code != 0, out
        assert "option not supported by this agent 'bind=127.0.0.1'" in out, out


def test_ws_status_lines_default_and_quiet(tmp_path):
    port = _free_port()
    out, code = _java(tmp_path, f"{WS}=port={port}", "-XX:+PrintCompilation")
    assert code == 0, out
    gz = _captures(tmp_path)[0].resolve()
    start = [l for l in out.splitlines() if l.startswith("tty-capture[ws]: streaming on")]
    assert len(start) == 1 and start[0].startswith(
        f"tty-capture[ws]: streaming on http://127.0.0.1:{port} (backup → "), out
    m = re.search(r"^tty-capture\[ws\]: captured (\d+) lines / (\d+) bytes → (.*)$", out, re.M)
    assert m and int(m.group(1)) > 10 and os.path.realpath(m.group(3)) == str(gz), out
    q = tmp_path / "q"
    q.mkdir()
    out, code = _java(q, f"{WS}=port={_free_port()},quiet", "-XX:+PrintCompilation")
    assert code == 0, out
    assert "tty-capture[" not in out, out[-500:]


def test_ws_capture_ul_backup_is_decorated(tmp_path):
    out, code = _java(tmp_path, f"{WS}=port={_free_port()},capture_ul,quiet", "-Xlog:gc",
                      main="GcLogTest")
    assert code == 0, out
    text = _only_capture(tmp_path, out)
    assert re.search(r"^\[\d+[.,]\d+s\]\[info\s*\]\[gc\s*\] GC\(\d+\) Pause", text, re.M), text[:400]


def test_ws_serves_dashboard_and_404(tmp_path):
    port = _free_port()
    proc = _popen(tmp_path, f"-agentpath:{WS}=port={port}", str(write_sleeper(tmp_path)))
    try:
        wait_for_port(proc, port)
        s = socket.create_connection(("127.0.0.1", port), timeout=5)
        s.sendall(b"GET / HTTP/1.1\r\nHost: x\r\n\r\n")
        page = b""
        while chunk := s.recv(65536):
            page += chunk
        s.close()
        assert page.startswith(b"HTTP/1.1 200 OK"), page[:200]
        assert b"<title>tty-ws live</title>" in page
        s = socket.create_connection(("127.0.0.1", port), timeout=5)
        s.sendall(b"POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n")
        assert s.recv(4096).startswith(b"HTTP/1.1 404"), "non-GET must get a 404"
        s.close()
    finally:
        _stop(proc)


def test_ws_malformed_headers_do_not_crash_jvm(tmp_path):
    """Regression: a header like 'X:' made the old parser throw out of the
    handler thread → std::terminate → JVM abort. Remote input must never take
    the VM down."""
    port = _free_port()
    proc = _popen(tmp_path, f"-agentpath:{WS}=port={port}", str(write_sleeper(tmp_path)))
    try:
        wait_for_port(proc, port)
        for request in (b"GET / HTTP/1.1\r\nHost:localhost\r\nX:\r\nUpgrade:websocket\r\n\r\n",
                        b"GET /ws HTTP/1.1\r\nUpgrade: websocket\r\n\r\n",  # no key
                        b"\r\n\r\n", b"garbage", b"GET\r\n\r\n"):
            s = socket.create_connection(("127.0.0.1", port), timeout=2)
            s.sendall(request)
            try:
                s.recv(4096)
            except OSError:
                pass
            s.close()
        time.sleep(0.5)
        assert proc.poll() is None, "JVM died handling malformed requests"
        socket.create_connection(("127.0.0.1", port), timeout=2).close()
    finally:
        _stop(proc)


def test_ws_port_in_use_keeps_jvm_alive(tmp_path):
    """A second JVM on the same port reports the bind failure and keeps
    running (gz backup still works); the first stays healthy."""
    port = _free_port()
    a = _popen(tmp_path, f"-agentpath:{WS}=port={port}", str(write_sleeper(tmp_path)))
    b_dir = tmp_path / "b"
    b_dir.mkdir()
    b = _popen(b_dir, f"-agentpath:{WS}=port={port}", str(write_sleeper(b_dir)))
    try:
        wait_for_port(a, port)
        time.sleep(2)
        assert b.poll() is None, f"second JVM died on port conflict (rc={b.returncode})"
        assert a.poll() is None, "first JVM died while second was binding"
    finally:
        out_a = _stop(a)
        out_b = _stop(b)
    assert f"cannot listen on port {port}" in out_a + out_b, out_a + out_b


@pytest.mark.parametrize("option,needle", [
    ("port=0", "port must be a number in 1-65535 'port=0'"),
    ("port=65536", "port must be a number in 1-65535 'port=65536'"),
    ("port=12ab", "port must be a number in 1-65535 'port=12ab'"),
    ("port=", "port must be a number in 1-65535 'port='"),
    ("badopt", "unknown option 'badopt'"),
])
def test_ws_bad_options_fail_startup_with_message(tmp_path, option, needle):
    out, code = _java(tmp_path, f"{WS}={option}")
    assert code != 0, f"{option!r} accepted:\n{out}"
    assert needle in out, out
    assert_no_crash(out, 1, option)


def test_ws_nonexistent_logdir_fails_startup(tmp_path):
    out, code = _java(tmp_path, f"{WS}=port={_free_port()},logdir={tmp_path}/missing")
    assert code != 0, out
    assert "could not open" in out, out
    assert_no_crash(out, 1, "ws nonexistent logdir")


def test_ws_skip_and_capture_ul(tmp_path):
    out, code = _java(tmp_path, f"{WS}=port={_free_port()},capture_ul,skip_original_write",
                      "-Xlog:gc", "-XX:+PrintCompilation", main="GcLogTest")
    assert code == 0, out
    assert "GC(" not in out, "skip_original_write must silence UL stdout too"
    text = _only_capture(tmp_path, out)
    assert "GC(" in text
    _assert_console_silenced(out, text)


def test_ws_handshake_unit():
    """SHA-1/base64 handshake helper against FIPS and RFC 6455 vectors."""
    binary = f"{REPO}/{_DIR}/build/ws_handshake_test"
    if not os.path.exists(binary):
        pytest.skip("ws_handshake_test not built (make -C tty-capture all)")
    out, code = run([binary], timeout=30)
    assert code == 0 and "PASS: ws_handshake" in out, out


# ── tty_jfr ──────────────────────────────────────────────────────────────────


def test_jfr_events_are_whole_print_compilation_lines(tmp_path):
    """Documented workflow: -XX:StartFlightRecording + `jfr print --events
    me.bechberger.TtyLog`. tty writes are fragments; each event must be one
    complete line."""
    rec = tmp_path / "out.jfr"
    out, code = _java(tmp_path, f"{JFR}=verbose", f"-XX:StartFlightRecording=filename={rec}",
                      "-XX:+PrintCompilation")
    assert code == 0, out
    events = _jfr_events(rec)
    compile_events = [e for e in events if "::" in e.get("message", "")]
    assert len(compile_events) > 10, f"too few compile events: {events[:5]}"
    assert not any("\n" in e["message"] for e in events), "an event spans several lines"
    # Compiler threads that print without the tty lock can interleave on the
    # console too; such a mixed line is rare, a fragment per write is not.
    bad = [e["message"] for e in compile_events if not _COMPILE_LINE.match(e["message"])]
    assert len(bad) <= len(compile_events) // 20, \
        f"{len(bad)}/{len(compile_events)} events are not whole PrintCompilation lines: {bad[:5]}"
    assert all(e["level"] == "" and e["area"] == "" for e in compile_events)
    for line in ("[tty-jfr] loaded", "[tty-jfr] JNI bridge ready", "[tty-jfr] drain thread started"):
        assert line in out, f"missing {line!r}:\n{out}"
    m = re.search(r"\[tty-jfr\] uninstalled  captured=(\d+) writes / (\d+) bytes  dropped=0", out)
    assert m and int(m.group(1)) > 0 and int(m.group(2)) > 0, out


def test_jfr_capture_ul_events_carry_level_and_tags(tmp_path):
    rec = tmp_path / "ul.jfr"
    out, code = _java(tmp_path, f"{JFR}=verbose,capture_ul",
                      f"-XX:StartFlightRecording=filename={rec}", "-Xlog:gc,gc+heap=debug",
                      main="GcLogTest")
    assert code == 0, out
    assert "[tty-jfr] LogStdoutOutput::write hooked" in out, out
    events = _jfr_events(rec)
    gc = [e for e in events if e.get("area") == "gc"]
    assert gc and all(e["level"] == "info" for e in gc), events[:10]
    assert any(re.match(r"GC\(\d+\) Pause", e["message"]) for e in gc), gc[:5]
    assert any(e.get("area") == "gc,heap" and e["level"] == "debug" for e in events), \
        f"multi-tag UL lines should carry their full tag set: {events[:10]}"


def test_jfr_skip_original_write_silences_tty(tmp_path):
    rec = tmp_path / "skip.jfr"
    out, code = _java(tmp_path, f"{JFR}=verbose,skip_original_write",
                      f"-XX:StartFlightRecording=filename={rec}", "-XX:+PrintCompilation")
    assert code == 0, out
    assert "[tty-jfr] loaded" in out, out
    events = "\n".join(e.get("message", "") for e in _jfr_events(rec))
    _assert_console_silenced(out, events)


def test_jfr_status_lines_default_and_quiet(tmp_path):
    out, code = _java(tmp_path, JFR, "-XX:+PrintCompilation")
    assert code == 0, out
    assert out.count("tty-capture[jfr]: emitting me.bechberger.TtyLog events") == 1, out[-500:]
    assert re.search(r"^tty-capture\[jfr\]: captured [1-9]\d* lines / [1-9]\d* bytes", out, re.M), out[-500:]
    out, code = _java(tmp_path, f"{JFR}=quiet", "-XX:+PrintCompilation")
    assert code == 0, out
    assert "tty-capture[" not in out, out[-500:]


def test_jfr_without_recording_is_harmless(tmp_path):
    """No StartFlightRecording: events are simply not recorded."""
    out, code = _java(tmp_path, f"{JFR}=verbose", "-XX:+PrintCompilation")
    assert code == 0, out
    assert "[tty-jfr] uninstalled" in out, out
    assert_no_crash(out, code, "tty-jfr without recording")


@pytest.mark.parametrize("option,needle", [
    ("bad_option_xyz", "unknown option 'bad_option_xyz'"),
    ("logdir=/tmp", "option not supported by this agent 'logdir=/tmp'"),
    ("port=7655", "option not supported by this agent 'port=7655'"),
])
def test_jfr_bad_options_fail_startup_with_message(tmp_path, option, needle):
    out, code = _java(tmp_path, f"{JFR}={option}")
    assert code != 0, f"{option!r} accepted:\n{out}"
    assert needle in out, out
    assert_no_crash(out, 1, option)


# ── several variants in one JVM ──────────────────────────────────────────────


def test_compressor_and_jfr_together(tmp_path):
    """Both want the same tty object: the first wins, the second refuses to
    stack ("already redirected") but its capture_ul hook still works, and the
    JVM survives a thread dump and shutdown."""
    rec = tmp_path / "both.jfr"
    write_sleeper(tmp_path)
    proc = _popen(tmp_path, "-XX:+PrintCompilation", "-Xlog:gc",
                  f"-XX:StartFlightRecording=filename={rec},dumponexit=true",
                  f"-agentpath:{COMPRESSOR}=logdir={tmp_path}",
                  f"-agentpath:{JFR}=capture_ul", "Sleeper.java")
    try:
        time.sleep(3)
        assert proc.poll() is None, "stacked tty hooks crashed at startup"
        run(["jcmd", str(proc.pid), "GC.run"], timeout=60)  # a GC after the recording started
        time.sleep(0.5)
        proc.send_signal(signal.SIGQUIT)
        time.sleep(1)
        assert proc.poll() is None, "JVM died after SIGQUIT with stacked hooks"
    finally:
        out = _stop(proc, timeout=30)
    assert "hs_err" not in out and not list(tmp_path.glob("hs_err_pid*")), out[-2000:]
    assert "[tty-jfr] ERROR: tty hook not installed: defaultStream::write is already " \
           "redirected" in out, out[-2000:]
    assert "Full thread dump" in _only_capture(tmp_path, out)
    assert any(e.get("area") == "gc" for e in _jfr_events(rec)), "jfr capture_ul inactive"
