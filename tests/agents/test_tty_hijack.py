"""tty-hijack (base, ws, and jfr variants)."""
import glob
import gzip
import os
import signal
import socket
import subprocess
import time

from conftest import REPO, agent, lib_ext, run, _start_sleeper, stop, \
    write_sleeper

def test_tty_hijack_writes_gz(tmp_path):
    # A workload class, not `-version`: the capture must be non-empty, so the
    # gz must actually exist after this specific run — no stale artifacts.
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}=quiet",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"tty-hijack run exited {code}:\n{out}"
    gz_files = list(tmp_path.glob("tty_hijack_*.log.gz"))
    assert gz_files, f"Expected tty_hijack_*.log.gz in cwd:\n{out}"
    assert os.path.getsize(gz_files[0]) > 0, "gz file is empty"


def test_tty_hijack_gz_contains_real_tty_output(tmp_path):
    # A real workload (Test) — `java -version` exits too early and the capture
    # would be empty, which is exactly what this test must not accept.
    # Not quiet here: this also proves the VMDeath revert marker (tty-hijack's
    # own `make test` runs with =quiet, so the marker only shows unquieted).
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    gz_files = list(tmp_path.glob("tty_hijack_*.log.gz"))
    assert gz_files, f"No tty_hijack_*.log.gz written to cwd:\n{out}"
    data = gzip.decompress(gz_files[0].read_bytes())
    assert len(data) > 0, "captured tty buffer is empty"
    assert b"::" in data, \
        f"gzip does not look like captured compiler output: {data[:200]!r}"
    assert "tty-hijack: patch reverted on VMDeath" in out, \
        f"Missing VMDeath revert marker:\n{out}"


def test_tty_hijack_ws_malformed_headers_do_not_crash_jvm(tmp_path):
    """Regression: a header like 'X:' (no space after the colon) made the
    HTTP parser call substr(colon+2) → std::out_of_range → uncaught →
    std::terminate on the handler thread → whole JVM aborts.  Remote input
    must never be able to take down the VM."""
    sleeper = write_sleeper(tmp_path)
    port = 27655
    proc = subprocess.Popen([
        "java",
        f"-agentpath:{REPO}/tty-hijack/libtty_hijack_ws.{lib_ext()}"
        f"=port={port},quiet",
        str(sleeper),
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
       text=True, cwd=tmp_path)
    try:
        # Wait for the WS server to start listening.
        sock = None
        for _ in range(100):
            try:
                sock = socket.create_connection(("127.0.0.1", port), timeout=0.3)
                break
            except OSError:
                assert proc.poll() is None, \
                    f"JVM exited before accepting connections (rc={proc.returncode})"
                time.sleep(0.1)
        assert sock, "tty-hijack-ws server never started listening"
        # Malformed upgrade request: bare 'X:' header + no-space values.
        sock.sendall(b"GET / HTTP/1.1\r\nHost:localhost\r\nX:\r\n"
                     b"Upgrade:websocket\r\nConnection:keep-alive\r\n\r\n")
        try:
            sock.recv(4096)
        except OSError:
            pass
        sock.close()
        time.sleep(0.5)
        assert proc.poll() is None, \
            "JVM died handling a malformed header — std::terminate regression"
        # Second connection still served: the server thread itself survived.
        sock2 = socket.create_connection(("127.0.0.1", port), timeout=2)
        sock2.close()
    finally:
        stop(proc)


def test_tty_hijack_ws_second_instance_survives_port_conflict(tmp_path):
    """Two JVMs binding the same WS port: the second agent's bind() must fail
    gracefully (server thread exits, perror logged) without taking the JVM
    down — and the first must stay healthy throughout."""
    port = 27657
    a = _start_sleeper(
        tmp_path,
        f"{REPO}/tty-hijack/libtty_hijack_ws.{lib_ext()}=port={port},quiet", port)
    b_dir = tmp_path / "b"
    b_dir.mkdir()
    write_sleeper(b_dir)
    b = subprocess.Popen(
        ["java",
         f"-agentpath:{REPO}/tty-hijack/libtty_hijack_ws.{lib_ext()}=port={port},quiet",
         str(b_dir / "Sleeper.java")],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=b_dir)
    try:
        time.sleep(2)
        assert b.poll() is None, \
            f"second JVM died on port conflict (rc={b.returncode})"
        assert a.poll() is None, "first JVM died while second was binding"
    finally:
        for p in (a, b):
            stop(p, timeout=15)


def test_tty_hijack_sigterm_captures_and_reverts(tmp_path):
    """External-signal shutdown: SIGTERM must still flush the capture (the JVM
    runs its normal shutdown path, which DOES fire VMDeath) and exit 143
    without a crash.

    Fixture details, established empirically:
      * -Xlog:gc / unified logging bypass the buffered tty stream, so GC lines
        never enter the ring buffer — can't be used to fill it.
      * SIGQUIT prints the thread dump THROUGH the tty stream — it fills the
        ring buffer and (sanity) must leave the JVM alive.
      * An empty buffer intentionally produces no capture file.
    """
    sleeper = write_sleeper(tmp_path)
    proc = subprocess.Popen(
        ["java", f"-agentpath:{agent('tty-hijack')}=quiet", str(sleeper)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    time.sleep(3)
    assert proc.poll() is None, f"JVM died before signals (rc={proc.returncode})"
    proc.send_signal(3)  # SIGQUIT → thread dump via tty → ring buffer
    time.sleep(1.5)
    assert proc.poll() is None, "JVM died on SIGQUIT thread dump"
    proc.send_signal(15)  # SIGTERM → VMDeath → capture flush
    out, _ = proc.communicate(timeout=30)
    assert proc.returncode == 143, f"SIGTERM rc={proc.returncode}, expected 143"
    assert "A fatal error has been detected" not in out, out
    gz = list(tmp_path.glob("tty_hijack_*.log.gz"))
    assert gz, f"no tty capture written after SIGTERM:\n{out}"
    captured = gzip.open(gz[0], "rb").read()
    assert b"Full thread dump" in captured, \
        f"capture lacks the SIGQUIT thread dump:\n{captured[:300]!r}"


def test_tty_hijack_double_agentpath(tmp_path):
    """Loading tty-hijack twice installs two independent per-instance vtable
    copies on the same defaultStream object. Hook chaining must work, both
    VMDeath cleanups must run, and at least one capture file must appear."""
    lib = agent("tty-hijack")
    write_sleeper(tmp_path)
    spec = f"-agentpath:{lib}=quiet,logdir={tmp_path}"
    proc = subprocess.Popen(["java", spec, spec, "Sleeper.java"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, cwd=tmp_path)
    try:
        time.sleep(2)
        assert proc.poll() is None, "double-loaded tty-hijack JVM died at startup"
        proc.send_signal(signal.SIGQUIT)  # fills both ring buffers (thread dump)
        time.sleep(1)
        assert proc.poll() is None, "JVM died after SIGQUIT with double tty-hijack"
    finally:
        out, _ = stop(proc, timeout=20)
    assert "hs_err" not in out, f"crash with double tty-hijack:\n{out[-2000:]}"
    assert not list(tmp_path.glob("hs_err_pid*")), "hs_err written"
    assert glob.glob(str(tmp_path / "tty_hijack_*.log.gz")), \
        f"no capture written with double tty-hijack:\n{out[-2000:]}"


def test_tty_hijack_base_and_jfr_variant_coexist(tmp_path):
    """tty-hijack (base) and tty-hijack-jfr BOTH install an InstanceVtablePatch
    on the same _tty/defaultStream singleton (the JFR variant also patches the
    LogStdoutOutput/LogStderrOutput vtables). Loading both must chain the two
    instance hooks correctly: tty traffic flows to the capture buffer, JVM
    stays stable through a SIGQUIT dump, and shutdown is crash-free."""
    base = agent("tty-hijack")
    jfr = f"{REPO}/tty-hijack/libtty_hijack_jfr.{lib_ext()}"
    write_sleeper(tmp_path)
    proc = subprocess.Popen(
        ["java", "-XX:+PrintCompilation",
         f"-agentpath:{base}=quiet,logdir={tmp_path}",
         f"-agentpath:{jfr}=quiet", "Sleeper.java"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    try:
        time.sleep(3)
        assert proc.poll() is None, "base+jfr tty hooks crashed at startup"
        proc.send_signal(signal.SIGQUIT)  # thread dump through both hooks
        time.sleep(1)
        assert proc.poll() is None, "JVM died after SIGQUIT with stacked tty hooks"
    finally:
        out, _ = stop(proc, timeout=20)
    assert "hs_err" not in out, f"crash with stacked tty hooks:\n{out[-2000:]}"
    assert not list(tmp_path.glob("hs_err_pid*")), "hs_err written"
    gz = glob.glob(str(tmp_path / "tty_hijack_*.log.gz"))
    assert gz, f"base agent capture missing with stacked hooks:\n{out[-2000:]}"
    assert os.path.getsize(gz[0]) > 0, "capture is empty — the chained hook swallowed the writes"


def test_tty_hijack_logdir_nonexistent_degrades_cleanly(tmp_path):
    """The capture is flushed at VMDeath via gzopen(). A logdir that does not
    exist makes gzopen fail; the agent must log the failure and let the JVM
    shut down normally (rc 0) — never crash or wedge shutdown. A workload class
    (not -version) is needed so the buffer is non-empty and flush actually runs."""
    missing = tmp_path / "no_such_dir"
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}=logdir={missing}",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"logdir-missing run exited {code}:\n{out}"
    assert "gzopen" in out and "failed" in out.lower(), \
        f"expected a gzopen failure log line:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"
    assert not list(missing.glob("*")) if missing.exists() else True, \
        "agent must not create the missing directory"


def test_tty_hijack_logdir_oversized_path_truncates_safely(tmp_path):
    """g_logdir is a fixed 1024-byte buffer; an over-long logdir is truncated
    (strncpy), producing a path longer than NAME_MAX. gzopen then fails with
    ENAMETOOLONG — the agent must log it and the JVM must still exit cleanly,
    with no buffer overflow."""
    long_dir = "/tmp/" + "d" * 1200
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}=logdir={long_dir}",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"oversized-logdir run exited {code}:\n{out}"
    assert "gzopen" in out and "failed" in out.lower(), \
        f"expected a gzopen failure log line:\n{out}"
    assert "hs_err" not in out, f"buffer overflow / crash:\n{out}"


def test_tty_hijack_ws_logdir_nonexistent_degrades_cleanly(tmp_path):
    """The ws variant shares the base agent's fixed 1024-byte g_logdir +
    gzopen-at-VMDeath flush. A nonexistent logdir must fail the gzopen, log it,
    and leave the JVM healthy — SIGTERM shutdown must produce no crash."""
    sleeper = write_sleeper(tmp_path)
    missing = tmp_path / "no_such_dir"
    port = 27661
    proc = subprocess.Popen([
        "java",
        f"-agentpath:{REPO}/tty-hijack/libtty_hijack_ws.{lib_ext()}"
        f"=port={port},quiet,logdir={missing}",
        str(sleeper),
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    out, _ = stop(proc, timeout=20)  # SIGTERM → VMDeath flush runs, gzopen fails
    assert "A fatal error has been detected" not in out, f"crash:\n{out[-1500:]}"
    assert not list(tmp_path.glob("hs_err_pid*")), "hs_err written"



def test_tty_hijack_unknown_option_warns_but_does_not_abort(tmp_path):
    """An unknown agent option (e.g. a typo like `logdr=`) must produce a loud
    WARNING on stderr and be ignored — never a silent no-op, never an abort.
    The agent still captures and flushes normally (rc 0, gz written to cwd)."""
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}=logdr=/nonexistent_typo,quiet",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"unknown-option run exited {code}:\n{out}"
    assert "unknown option" in out and "logdr=/nonexistent_typo" in out, \
        f"expected a loud unknown-option warning naming the bad token:\n{out}"
    # The typo'd logdir was ignored, so the gz still lands in cwd.
    assert list(tmp_path.glob("tty_hijack_*.log.gz")), \
        f"gz missing — unknown option should fall back to default logdir:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"


def test_tty_hijack_empty_logdir_falls_back_to_default(tmp_path):
    """`logdir=` with an empty value must be treated as 'not specified' and
    fall back to the default cwd — not leave g_logdir empty (which would make
    gzopen fail and lose the capture). The gz must land in cwd."""
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}=logdir=,quiet",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"empty-logdir run exited {code}:\n{out}"
    assert list(tmp_path.glob("tty_hijack_*.log.gz")), \
        f"gz missing in cwd — empty logdir= must fall back to default '.':\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"
