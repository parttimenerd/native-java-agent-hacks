"""tty-capture (base, ws, and jfr variants)."""
import glob
import gzip
import os
import signal
import socket
import subprocess
import time

from conftest import REPO, lib_ext, run, _start_sleeper, stop, \
    write_sleeper

def _compressor():
    return f"{REPO}/tty-capture/libtty_compressor.{lib_ext()}"

def _ws():
    return f"{REPO}/tty-capture/libtty_ws.{lib_ext()}"

def _jfr():
    return f"{REPO}/tty-capture/libtty_jfr.{lib_ext()}"

_TEST_CP = ["-cp", f"{REPO}/tty-capture/test"]

def test_tty_hijack_writes_gz(tmp_path):
    # A workload class, not `-version`: the capture must be non-empty, so the
    # gz must actually exist after this specific run — no stale artifacts.
    out, code = run([
        "java",
        f"-agentpath:{_compressor()}=quiet",
        "-XX:+PrintCompilation", "-Xlog:disable",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"tty-capture run exited {code}:\n{out}"
    gz_files = list(tmp_path.glob("log_file_*.gz"))
    assert gz_files, f"Expected log_file_*.gz in cwd:\n{out}"
    assert os.path.getsize(gz_files[0]) > 0, "gz file is empty"


def test_tty_hijack_gz_contains_real_tty_output(tmp_path):
    # A real workload (Test) — `java -version` exits too early and the capture
    # would be empty, which is exactly what this test must not accept.
    # verbose=true here: this also proves the VMDeath revert marker (tty-capture's
    # own `make test` runs with =quiet, so the marker only shows in verbose mode).
    out, code = run([
        "java",
        f"-agentpath:{_compressor()}=verbose",
        "-XX:+PrintCompilation", "-Xlog:disable",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=60)
    gz_files = list(tmp_path.glob("log_file_*.gz"))
    assert gz_files, f"No log_file_*.gz written to cwd:\n{out}"
    data = gzip.decompress(gz_files[0].read_bytes())
    assert len(data) > 0, "captured tty buffer is empty"
    assert b"::" in data, \
        f"gzip does not look like captured compiler output: {data[:200]!r}"
    assert "[tty-compressor] patch reverted and log closed" in out, \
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
        f"-agentpath:{_ws()}"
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
        assert sock, "tty-capture-ws server never started listening"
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
        f"{_ws()}=port={port},quiet", port)
    b_dir = tmp_path / "b"
    b_dir.mkdir()
    write_sleeper(b_dir)
    b = subprocess.Popen(
        ["java",
         f"-agentpath:{_ws()}=port={port},quiet",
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
        ["java", f"-agentpath:{_compressor()}=quiet", str(sleeper)],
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
    gz = list(tmp_path.glob("log_file_*.gz"))
    assert gz, f"no tty capture written after SIGTERM:\n{out}"
    captured = gzip.open(gz[0], "rb").read()
    assert b"Full thread dump" in captured, \
        f"capture lacks the SIGQUIT thread dump:\n{captured[:300]!r}"


def test_tty_hijack_double_agentpath(tmp_path):
    """Loading tty-capture twice installs two independent per-instance vtable
    copies on the same defaultStream object. Hook chaining must work, both
    VMDeath cleanups must run, and at least one capture file must appear."""
    lib = _compressor()
    write_sleeper(tmp_path)
    spec = f"-agentpath:{lib}=quiet,logdir={tmp_path}"
    proc = subprocess.Popen(["java", spec, spec, "Sleeper.java"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, cwd=tmp_path)
    try:
        time.sleep(2)
        assert proc.poll() is None, "double-loaded tty-capture JVM died at startup"
        proc.send_signal(signal.SIGQUIT)  # fills both ring buffers (thread dump)
        time.sleep(1)
        assert proc.poll() is None, "JVM died after SIGQUIT with double tty-capture"
    finally:
        out, _ = stop(proc, timeout=20)
    assert "hs_err" not in out, f"crash with double tty-capture:\n{out[-2000:]}"
    assert not list(tmp_path.glob("hs_err_pid*")), "hs_err written"
    assert glob.glob(str(tmp_path / "log_file_*.gz")), \
        f"no capture written with double tty-capture:\n{out[-2000:]}"


def test_tty_hijack_base_and_jfr_variant_coexist(tmp_path):
    """tty-capture (base) and tty-capture-jfr BOTH install an InstanceVtablePatch
    on the same _tty/defaultStream singleton (the JFR variant also patches the
    LogStdoutOutput/LogStderrOutput vtables). Loading both must chain the two
    instance hooks correctly: tty traffic flows to the capture buffer, JVM
    stays stable through a SIGQUIT dump, and shutdown is crash-free."""
    base = _compressor()
    jfr = _jfr()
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
    gz = glob.glob(str(tmp_path / "log_file_*.gz"))
    assert gz, f"base agent capture missing with stacked hooks:\n{out[-2000:]}"
    assert os.path.getsize(gz[0]) > 0, "capture is empty — the chained hook swallowed the writes"


def test_tty_hijack_logdir_nonexistent_degrades_cleanly(tmp_path):
    """A nonexistent logdir causes the agent to fail at load time (JNI_ERR):
    it logs a failure and the JVM exits non-zero — never crashes or writes
    an hs_err. A clean non-zero exit is acceptable (not a crash)."""
    missing = tmp_path / "no_such_dir"
    out, code = run([
        "java",
        f"-agentpath:{_compressor()}=logdir={missing}",
        "-XX:+PrintCompilation", "-Xlog:disable",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=60)
    assert code != 0, f"expected non-zero exit for nonexistent logdir, got {code}:\n{out}"
    assert "failed" in out.lower() or "error" in out.lower(), \
        f"expected a failure log line:\n{out}"
    assert "A fatal error has been detected" not in out, f"crash:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"
    assert not list(missing.glob("*")) if missing.exists() else True, \
        "agent must not create the missing directory"


def test_tty_hijack_logdir_oversized_path_truncates_safely(tmp_path):
    """g_logdir is a fixed 1024-byte buffer; an over-long logdir is truncated.
    The truncated path either fails at open (load-time JNI_ERR) or at gzopen
    (ENAMETOOLONG at VMDeath). Either way the JVM must not crash."""
    long_dir = "/tmp/" + "d" * 1200
    out, code = run([
        "java",
        f"-agentpath:{_compressor()}=logdir={long_dir}",
        "-XX:+PrintCompilation", "-Xlog:disable",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=60)
    assert "A fatal error has been detected" not in out, f"crash:\n{out}"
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
        f"-agentpath:{_ws()}"
        f"=port={port},quiet,logdir={missing}",
        str(sleeper),
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    out, _ = stop(proc, timeout=20)  # SIGTERM → VMDeath flush runs, gzopen fails
    assert "A fatal error has been detected" not in out, f"crash:\n{out[-1500:]}"
    assert not list(tmp_path.glob("hs_err_pid*")), "hs_err written"



def test_tty_hijack_unknown_option_errors_with_message(tmp_path):
    """An unknown agent option (e.g. a typo like `logdr=`) must produce a loud
    error on stderr naming the bad token — the JVM exits non-zero."""
    out, code = run([
        "java",
        f"-agentpath:{_compressor()}=logdr=/nonexistent_typo",
        "-XX:+PrintCompilation", "-Xlog:disable",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=60)
    assert code != 0, f"expected non-zero exit for unknown option, got {code}:\n{out}"
    assert "unknown option" in out and "logdr=" in out, \
        f"expected error naming the bad token:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"


def test_tty_hijack_empty_logdir_errors(tmp_path):
    """`logdir=` with an empty value is a fatal option error — the JVM exits
    non-zero with a message, never silently falling back to cwd."""
    out, code = run([
        "java",
        f"-agentpath:{_compressor()}=logdir=",
        "-XX:+PrintCompilation", "-Xlog:disable",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=60)
    assert code != 0, f"expected non-zero exit for empty logdir=, got {code}:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"


def test_tty_compressor_captures_ul_gc_output(tmp_path):
    """UL -Xlog:gc output (routed to stdout, not tty) is captured in the gz
    when capture_ul is set."""
    out, code = run([
        "java",
        f"-agentpath:{_compressor()}=capture_ul",
        "-Xlog:gc:stdout",
        *_TEST_CP, "GcLogTest",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"run failed ({code}):\n{out}"
    gz_files = list(tmp_path.glob("log_file_*.gz"))
    assert gz_files, f"No gz written:\n{out}"
    data = gzip.decompress(gz_files[0].read_bytes())
    assert len(data) > 0, "gz is empty"
    assert b"GC(" in data, \
        f"GC log not captured (capture_ul hook missing?): {data[:300]!r}"


def test_tty_ws_captures_ul_gc_output(tmp_path):
    """UL -Xlog:gc output is forwarded to the gz backup when capture_ul is set."""
    out, code = run([
        "java",
        f"-agentpath:{_ws()}=capture_ul",
        "-Xlog:gc:stdout",
        *_TEST_CP, "GcLogTest",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"run failed ({code}):\n{out}"
    gz_files = list(tmp_path.glob("log_file_*.gz"))
    assert gz_files, f"No gz backup written:\n{out}"
    data = gzip.decompress(gz_files[0].read_bytes())
    assert b"GC(" in data, \
        f"GC log not in gz backup (capture_ul hook missing?): {data[:300]!r}"


# ── tty-jfr variant targeted tests ──────────────────────────────────────────


def test_tty_jfr_loads_without_crash(tmp_path):
    """JFR agent loads cleanly, logs lifecycle messages, exits 0."""
    out, code = run([
        "java",
        f"-agentpath:{_jfr()}=verbose",
        "-XX:+PrintCompilation",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=90)
    assert code == 0, f"tty-jfr exited {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]
    # Verbose lifecycle lines
    assert "[tty-jfr] loaded" in out, f"Missing load log:\n{out}"
    assert "[tty-jfr] JNI bridge ready" in out, f"Missing JNI bridge line:\n{out}"
    assert "[tty-jfr] drain thread started" in out, f"Missing drain-thread line:\n{out}"


def test_tty_jfr_reverts_on_vmdeath(tmp_path):
    """JFR agent uninstalls cleanly at VMDeath and logs the stats line."""
    out, code = run([
        "java",
        f"-agentpath:{_jfr()}=verbose",
        "-XX:+PrintCompilation",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=90)
    assert code == 0, f"tty-jfr exited {code}:\n{out}"
    # VMDeath → uninstall() logs "uninstalled  captured=N writes / M bytes"
    assert "[tty-jfr] uninstalled" in out, \
        f"Missing VMDeath uninstall log:\n{out}"
    assert "writes" in out and "bytes" in out, \
        f"Stats line missing from uninstall log:\n{out}"


def test_tty_jfr_produces_jfr_file(tmp_path):
    """When StartFlightRecording is active the agent emits events and a .jfr
    file is produced on exit — proves the JNI bridge can emit events without
    crashing the JVM."""
    jfr_out = tmp_path / "tty_jfr_test.jfr"
    out, code = run([
        "java",
        f"-agentpath:{_jfr()}=verbose",
        f"-XX:StartFlightRecording=filename={jfr_out},dumponexit=true",
        "-XX:+PrintCompilation",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=120)
    assert code == 0, f"tty-jfr with StartFlightRecording exited {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert jfr_out.exists(), f".jfr file not written:\n{out}"
    assert jfr_out.stat().st_size > 0, ".jfr file is empty"
    # Agent must have captured something (PrintCompilation produces many writes)
    assert "[tty-jfr] uninstalled" in out, f"Missing VMDeath uninstall:\n{out}"
    # The captured counts should be non-zero
    import re
    m = re.search(r"captured=(\d+) writes / (\d+) bytes", out)
    assert m, f"Could not parse captured counts:\n{out}"
    assert int(m.group(1)) > 0, f"No writes captured (agent hook inactive?):\n{out}"
    assert int(m.group(2)) > 0, f"No bytes captured:\n{out}"


def test_tty_jfr_captures_gc_output_with_capture_ul(tmp_path):
    """capture_ul option hooks LogStdoutOutput::write; the agent runs without
    crash alongside -Xlog:gc output and reports non-zero bytes captured."""
    import re
    out, code = run([
        "java",
        f"-agentpath:{_jfr()}=verbose,capture_ul",
        "-Xlog:gc:stdout",
        *_TEST_CP, "GcLogTest",
    ], cwd=tmp_path, timeout=90)
    assert code == 0, f"tty-jfr capture_ul exited {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "[tty-jfr] LogStdoutOutput::write hooked" in out, \
        f"capture_ul hook not installed:\n{out}"
    # Shutdown stats must reflect at least some captured writes
    m = re.search(r"captured=(\d+) writes / (\d+) bytes", out)
    assert m, f"Could not parse captured counts:\n{out}"
    assert int(m.group(1)) > 0, f"No writes captured:\n{out}"


def test_tty_jfr_unknown_option_errors_with_message(tmp_path):
    """An unknown option to the JFR agent causes a clean JNI_ERR (non-zero exit,
    no crash) with an error naming the bad token."""
    out, code = run([
        "java",
        f"-agentpath:{_jfr()}=bad_option_xyz",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=60)
    assert code != 0, f"expected non-zero exit for unknown option, got {code}:\n{out}"
    assert "unknown option" in out, f"expected 'unknown option' in output:\n{out}"
    assert "bad_option_xyz" in out, f"expected bad token named in output:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]


def test_tty_jfr_skip_original_write_silences_tty(tmp_path):
    """skip_original_write must suppress tty output (PrintCompilation lines
    must not appear) while the JVM still exits cleanly."""
    import re
    out, code = run([
        "java",
        f"-agentpath:{_jfr()}=verbose,skip_original_write",
        "-XX:+PrintCompilation",
        *_TEST_CP, "Test",
    ], cwd=tmp_path, timeout=90)
    assert code == 0, f"skip_original_write exited {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]
    # PrintCompilation lines go through tty — they must be silenced.
    # A typical compilation line starts with an integer method id: "   123   ..."
    compilation_lines = [l for l in out.splitlines()
                         if re.match(r'\s+\d+\s+\d+\s+', l)]
    assert not compilation_lines, \
        f"PrintCompilation output not silenced (skip_original_write broken?):\n{out[:1000]}"
    # The agent itself still logs via INFO to stderr (bypass tty), so verbose
    # lifecycle lines should still appear.
    assert "[tty-jfr] loaded" in out, f"Missing agent load log:\n{out}"


def test_tty_jfr_capture_ul_emits_jfr_events(tmp_path):
    """capture_ul + StartFlightRecording: GC log lines from -Xlog:gc must
    actually appear as me.bechberger.TtyLog events in the JFR recording,
    not just increment the stats counter."""
    import subprocess
    jfr_out = tmp_path / "capture_ul_events.jfr"
    out, code = run([
        "java",
        f"-agentpath:{_jfr()}=verbose,capture_ul",
        f"-XX:StartFlightRecording=filename={jfr_out},dumponexit=true",
        "-Xlog:gc:stdout",
        *_TEST_CP, "GcLogTest",
    ], cwd=tmp_path, timeout=120)
    assert code == 0, f"capture_ul+JFR exited {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert jfr_out.exists(), f".jfr file not written:\n{out}"
    # Use `jfr print` to verify TtyLog events with area="gc" were recorded.
    jfr_print = subprocess.run(
        ["jfr", "print", "--events", "TtyLog", str(jfr_out)],
        capture_output=True, text=True, timeout=30,
    )
    events = jfr_print.stdout
    assert 'area = "gc"' in events, \
        (f"No TtyLog events with area='gc' found in JFR recording "
         f"(capture_ul hook may not be emitting events):\n{events[:800]}")
