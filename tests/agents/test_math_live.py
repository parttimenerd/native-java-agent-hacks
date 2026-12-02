"""math-live (headless check + HTTP control-plane robustness)."""
import glob
import platform
import socket
import subprocess
import threading
import time

import pytest

from conftest import REPO, lib_ext, run, _start_sleeper, post_control, stop, \
    wait_for_port, write_sleeper

# math-live uses hand-written aarch64 stubs — not yet ported to x86_64.
# The agent loads gracefully on other arches but disables itself.
pytestmark = pytest.mark.skipif(
    platform.machine() not in ("arm64", "aarch64"),
    reason="math-live stubs are aarch64-only; x86_64 port not yet implemented"
)

def test_math_live_headless_check():
    """math-live is excluded from the root test loop (its Playwright target
    needs a browser + second terminal), but the self-contained headless check
    MUST run in CI: REPL smoke + agent interception via /control."""
    out, code = run(["make", "-C", f"{REPO}/math-live", "check"], timeout=900)
    assert code == 0, f"math-live headless check failed:\n{out}"
    assert "PASS: math-live" in out, out


def test_math_live_http_hostile_inputs_keep_jvm_alive(tmp_path):
    """The math-live agent ships a hand-written HTTP+JSON server in C++, one
    recv() per request. Remote input must never destabilize the JVM: binary
    garbage, truncated requests, oversized requests, malformed JSON, absurd
    numbers, non-numeric values, empty connects."""
    port = 27667
    proc = _start_sleeper(
        tmp_path, f"{REPO}/math-live/agent/libmath_live.{lib_ext()}=port={port}", port)
    probes = [
        b"\x00\xff\xfe" * 300,                                     # binary garbage
        b"GET",                                                    # truncated request line
        b"GET /" + b"A" * 20000 + b" HTTP/1.0\r\n\r\n",            # overread longer than buf
        b"POST /control HTTP/1.1\r\nContent-Length: 4\r\n\r\n{",   # truncated JSON
        b'POST /control HTTP/1.1\r\nContent-Length: 19\r\n\r\n{"method":"boom"}',
        b'POST /control HTTP/1.1\r\n\r\n{"method":"setAbsMode","arg":-21474836499999}',
        b'POST /control HTTP/1.1\r\n\r\n{"method":"setRandomOverride","enabled":true,"value":"abc"}',
        b'POST /control HTTP/1.1\r\nContent-Length: 999999\r\n\r\n',  # huge CL, no body
    ]
    try:
        for i, payload in enumerate(probes):
            s = socket.create_connection(("127.0.0.1", port), timeout=2)
            s.sendall(payload)
            try:
                s.recv(65536)
            except OSError:
                pass
            s.close()
            # bare connect + close (no data at all)
            socket.create_connection(("127.0.0.1", port), timeout=2).close()
            time.sleep(0.05)
            assert proc.poll() is None, \
                f"JVM died after hostile probe #{i} ({payload[:60]!r})"
        # Server must still serve valid traffic after the whole battery.
        s = socket.create_connection(("127.0.0.1", port), timeout=2)
        s.sendall(b"GET /status HTTP/1.1\r\nHost: x\r\n\r\n")
        reply = s.recv(65536)
        s.close()
        assert reply.startswith(b"HTTP/1.1 200"), \
            f"status endpoint gone after battery: {reply[:120]!r}"
    finally:
        stop(proc)


def test_math_live_double_load_two_ports(tmp_path):
    """math-live loaded twice with different ports (separate dylib instances,
    separate state) must serve both ports; the second instance's Method* stubs
    chain onto the first's — revert order at VMDeath must not crash."""
    ml = f"{REPO}/math-live/agent/libmath_live.{lib_ext()}"
    write_sleeper(tmp_path)
    p1, p2 = 27891, 27892
    proc = subprocess.Popen(
        ["java", f"-agentpath:{ml}=port={p1}", f"-agentpath:{ml}=port={p2}", "Sleeper.java"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    try:
        for port in (p1, p2):
            reply = b""
            for _ in range(200):
                try:
                    s = socket.create_connection(("127.0.0.1", port), timeout=0.3)
                    s.sendall(b"GET /status HTTP/1.1\r\nHost: x\r\n\r\n")
                    reply = s.recv(65536)
                    s.close()
                    break
                except OSError:
                    if proc.poll() is not None:
                        out, _ = proc.communicate(timeout=10)
                        pytest.fail(f"double-loaded math-live JVM died (port {port}, "
                                    f"rc={proc.returncode}):\n{out[-3000:]}")
                    time.sleep(0.05)
            assert reply.startswith(b"HTTP/1.1 200"), \
                f"port {port} did not serve with double math-live: {reply[:80]!r}"
    finally:
        out, _ = stop(proc, timeout=20)
    assert "hs_err" not in out, f"crash with double math-live:\n{out[-2000:]}"


# NOTE: no string concat in this workload — StringConcatFactory bootstrap (and
# other JDK internals) use Math.min/max themselves, so deliberately-broken Math
# modes are allowed to crash *application code*; we verify JVM-level stability.
# NOTE: JDK internals (StringConcatFactory, Throwable machinery, ...) call
# Math.min/max too — while a "lying" mode is active, arbitrary app-level
# exceptions are the documented contract. The loop therefore swallows
# Throwables so the workload keeps generating stub calls through ALL modes;
# no string concatenation anywhere (its bootstrap calls Math itself).
_ML_LOOP_SRC = r"""
public class MLoop {
    public static void main(String[] a) throws Exception {
        long end = System.currentTimeMillis() + 8000;
        while (System.currentTimeMillis() < end) {
            try {
                double acc = 0;
                for (int i = 0; i < 100000; i++) {
                    acc += Math.min(i % 7, i % 11) + Math.max(i % 7, i % 11)
                         + Math.abs(-i) + Math.floor(i * 0.1);
                }
                if (Math.random() < 0.0001) acc += 1;
            } catch (Throwable ignored) {
                // broken-Math fallout — keep the workload alive
            }
        }
        System.out.println("MLOOP-DONE");
    }
}
"""


def test_math_live_control_plane_race_under_load(tmp_path):
    """Hammer POST /control (mode flips, random override, bogus bodies) while the
    JVM runs a tight Math.* loop whose entry-point stubs are being atomic-swapped
    mid-execution. The swap is a lock-free pointer store into Metaspace, so it
    must be crash-free at the NATIVE level (no hs_err, no signal death). The
    Java process MAY exit early: JDK internals themselves use Math.min/max and
    a "lying" mode legitimately breaks application/JDK code — that is the
    documented contract of the agent, not a bug."""
    ml = f"{REPO}/math-live/agent/libmath_live.{lib_ext()}"
    mloop = tmp_path / "MLoop.java"
    mloop.write_text(_ML_LOOP_SRC)
    port = 27893
    served200 = [0]
    proc = subprocess.Popen(
        ["java", f"-agentpath:{ml}=port={port}", str(mloop)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    try:
        assert proc.poll() is None, "JVM died at startup"
        try:
            wait_for_port(proc, port)
        except AssertionError:
            out, _ = proc.communicate(timeout=10)
            pytest.fail(f"math-live died before serving:\n{out[-3000:]}")
        # Let the source-launcher / metafactory bootstrap finish BEFORE lying
        # about Math — flipping modes while the launcher still links classes
        # kills the app thread (documented contract, not a bug).
        time.sleep(1.0)

        bodies_ok = [b'{"method":"setMinMode","arg":0}',
                     b'{"method":"setMinMode","arg":1}',
                     b'{"method":"setMinMode","arg":2}',
                     b'{"method":"setMaxMode","arg":1}',
                     b'{"method":"setAbsMode","arg":2}',
                     b'{"method":"setFloorMode","arg":1}',
                     b'{"method":"setRandomOverride","enabled":true,"value":1.5}',
                     b'{"method":"setRandomOverride","enabled":false}']
        bodies_bad = [b'', b'not-json', b'{"method":"nope"}',
                      b'{"method":"setMinMode","arg":999}', b'{']

        def hammer(kind, until):
            bodies = [bodies_ok, bodies_bad, [b'{"method":"resetCounters"}']][kind]
            i = 0
            while time.time() < until:
                body = bodies[i % len(bodies)]
                i += 1
                if post_control(port, body):
                    served200[0] += 1

        until = time.time() + 4
        threads = [threading.Thread(target=hammer, args=(k, until), daemon=True)
                   for k in range(3)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        # Restore honest modes so the workload's final println can't break.
        for body in (b'{"method":"setMinMode","arg":0}', b'{"method":"setMaxMode","arg":0}',
                     b'{"method":"setAbsMode","arg":0}', b'{"method":"setFloorMode","arg":0}',
                     b'{"method":"setRandomOverride","enabled":false}'):
            post_control(port, body)
    finally:
        if proc.poll() is None:
            out, _ = stop(proc, timeout=20)
        else:
            out, _ = proc.communicate(timeout=20)
    rc = proc.returncode
    assert rc in (0, 1, 143, -15), f"unexpected exit (signal death?) rc={rc}:\n{out[-2000:]}"
    assert served200[0] > 120, \
        f"server answered {served200[0]} of ~hundreds during hammering:\n{out[-1500:]}"
    assert "hs_err" not in out, f"crash under control-plane race:\n{out[-2000:]}"
    assert not glob.glob(str(tmp_path / "hs_err_pid*")), "hs_err written"


def test_math_live_invalid_port_falls_back_to_default(tmp_path):
    """`port=abc` (non-numeric) and `port=99999` (out of range) must be rejected
    with a clear message and fall back to the default 7654 — not silently bind
    port 0 (ephemeral) or wrap through htons(uint16_t). The JVM stays healthy."""
    for bad in ("abc", "99999", "-1"):
        sleeper = write_sleeper(tmp_path, settle_s=20)
        proc = subprocess.Popen(
            ["java",
             f"-agentpath:{REPO}/math-live/agent/libmath_live.{lib_ext()}=port={bad}",
             str(sleeper)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, cwd=tmp_path)
        # The agent binds the default port 7654 after rejecting the bad value.
        wait_for_port(proc, 7654)
        out, _ = stop(proc, timeout=15)
        assert f"invalid port '{bad}'" in out, \
            f"expected an invalid-port warning for '{bad}':\n{out}"
        assert "localhost:7654" in out, \
            f"expected fallback to default port 7654 for bad port '{bad}':\n{out}"
        assert "A fatal error has been detected" not in out, f"crash:\n{out[-1500:]}"
