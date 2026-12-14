"""math-live: Method* surgery on java.lang.Math + loopback HTTP control plane."""
import glob
import json
import socket
import subprocess
import threading
import time

import pytest

from conftest import REPO, agent, post_control, run, stop, wait_for_port, write_sleeper

ML_DIR = "math-live/agent"


@pytest.fixture(scope="module")
def ml():
    """Path to the built agent library (math-live/agent/build/libmath_live.*)."""
    out, code = run(["make", "-C", f"{REPO}/{ML_DIR}", "all"], timeout=180)
    assert code == 0, f"math-live agent build failed:\n{out}"
    return agent(ML_DIR, lib="math_live")


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _raw(port, payload, timeout=5):
    """Send raw bytes, read until the server closes; return (status, body)."""
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as s:
        s.sendall(payload)
        reply = b""
        while True:
            chunk = s.recv(65536)
            if not chunk:
                break
            reply += chunk
    head, _, body = reply.partition(b"\r\n\r\n")
    status = int(head.split()[1]) if head.startswith(b"HTTP/1.1 ") else None
    return status, body.decode(errors="replace")


def _request(port, method, path, body=b"", headers=()):
    extra = "".join(f"{h}\r\n" for h in headers)
    req = (f"{method} {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n{extra}"
           f"Content-Length: {len(body)}\r\n\r\n").encode() + body
    return _raw(port, req)


def _control(port, obj, headers=()):
    status, body = _request(port, "POST", "/control", json.dumps(obj).encode(), headers)
    assert status == 200, f"/control {obj} -> {status} {body}"
    return json.loads(body)


def _status(port):
    status, body = _request(port, "GET", "/status")
    assert status == 200, body
    return json.loads(body)


def _wait_patched(proc, port, timeout_s=30):
    """The server listens from Agent_OnLoad on, i.e. while the VM is still
    bootstrapping; the patches land at VMInit. Wait for them — terminating a
    JVM mid-bootstrap aborts init (no VMDeath) and makes tests flaky."""
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        assert proc.poll() is None, f"JVM exited early (rc={proc.returncode})"
        if _status(port)["patched_methods"] == 5:
            return
        time.sleep(0.05)
    raise AssertionError("agent never patched the 5 Math methods")


def _start(tmp_path, ml, port, settle_s=60):
    sleeper = write_sleeper(tmp_path, settle_s)
    proc = subprocess.Popen(
        ["java", f"-agentpath:{ml}=port={port}", str(sleeper)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    wait_for_port(proc, port)
    _wait_patched(proc, port)
    return proc


def test_math_live_headless_check():
    """math-live is excluded from the root test loop (its Playwright target
    needs a browser + second terminal), but the self-contained headless check
    MUST run in CI: REPL smoke + agent interception via /control."""
    out, code = run(["make", "-C", f"{REPO}/math-live", "check"], timeout=900)
    assert code == 0, f"math-live headless check failed:\n{out}"
    assert "PASS: math-live" in out, out


# ── Behaviour of the patched methods ─────────────────────────────────────────

# Each byte on stdin computes one row of Math results; '.' acknowledges it.
# Reads go through FileInputStream directly and nothing between rows touches
# Math, so flipping "lying" modes cannot break the driver itself.
_DRIVER_SRC = r"""
import java.io.*;
public class MathDriver {
    public static void main(String[] a) throws Exception {
        InputStream in = new FileInputStream(FileDescriptor.in);
        long[][] ints = new long[8][];
        double[][] dbls = new double[8][];
        int n = 0;
        System.out.println("READY");
        System.out.flush();
        int c;
        while ((c = in.read()) != -1 && c != 'q') {
            ints[n] = new long[] {Math.min(3, 7), Math.max(3, 7), Math.abs(-5)};
            dbls[n] = new double[] {Math.floor(3.9), Math.random(), Math.random()};
            n++;
            System.out.write('.');
            System.out.flush();
        }
        for (int i = 0; i < n; i++)
            System.out.println("row" + i + " " + ints[i][0] + " " + ints[i][1] + " "
                + ints[i][2] + " " + dbls[i][0] + " " + dbls[i][1] + " " + dbls[i][2]);
    }
}
"""


@pytest.fixture(scope="module")
def driver_cp(tmp_path_factory):
    d = tmp_path_factory.mktemp("ml_driver")
    (d / "MathDriver.java").write_text(_DRIVER_SRC)
    out, code = run(["javac", "-d", str(d), str(d / "MathDriver.java")])
    assert code == 0, f"javac failed:\n{out}"
    return d


def test_math_live_modes_change_results_and_revert(ml, driver_cp):
    """Every mode reachable from /control changes what the *Java* code sees,
    the honest mode computes correct results (including a genuinely random
    Math.random), the stubs count calls, and VMDeath restores all 5 methods."""
    port = _free_port()
    proc = subprocess.Popen(
        ["java", "-Xint", f"-agentpath:{ml}=port={port}", "-cp", str(driver_cp), "MathDriver"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert proc.stdout.readline().strip() == b"READY"  # main() runs after VMInit

        def row():
            proc.stdin.write(b"r")
            proc.stdin.flush()
            assert proc.stdout.read(1) == b".", "driver did not acknowledge a row"

        assert _status(port)["patched_methods"] == 5
        _control(port, {"method": "resetCounters"})
        row()  # row0: everything honest
        for cmd in ("setMinMode", "setMaxMode", "setAbsMode", "setFloorMode"):
            assert _control(port, {"method": cmd, "arg": 1}) == {"ok": True}
        assert _control(port, {"method": "setRandomOverride", "enabled": True,
                               "value": 0.25}) == {"ok": True}
        row()  # row1: return-zero everywhere, random pinned to 0.25
        for cmd, mode in (("setMinMode", 2), ("setMaxMode", 2),
                          ("setAbsMode", 0), ("setFloorMode", 0)):
            _control(port, {"method": cmd, "arg": mode})
        _control(port, {"method": "setRandomOverride", "enabled": False})
        row()  # row2: min/max swapped, random honest again
        st = _status(port)
        assert (st["min_mode"], st["max_mode"], st["abs_mode"], st["floor_mode"]) == (2, 2, 0, 0)
        assert st["random_override"] is False
        assert st["random_value"] == pytest.approx(0.25), "value must survive enabled=false"
        for key in ("min", "max", "abs", "floor"):
            assert st["calls"][key] >= 3, f"stub for {key} did not count calls: {st}"
        assert st["calls"]["random"] >= 6, st
        for cmd in ("setMinMode", "setMaxMode"):
            _control(port, {"method": cmd, "arg": 0})
        proc.stdin.write(b"q")
        proc.stdin.close()
        proc.stdin = None
        out, err = proc.communicate(timeout=60)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.communicate()
    out, err = out.decode(), err.decode()
    assert proc.returncode == 0, f"driver exited {proc.returncode}:\n{out}\n{err}"
    rows = {}
    for line in out.splitlines():
        if line.startswith("row"):
            name, *vals = line.split()
            rows[name] = vals
    assert rows["row0"][:4] == ["3", "7", "5", "3.0"], rows
    r0 = [float(v) for v in rows["row0"][4:]]
    assert all(0.0 <= r < 1.0 for r in r0) and r0[0] != r0[1], \
        f"honest Math.random must be random, got {r0}"
    assert rows["row1"] == ["0", "0", "0", "0.0", "0.25", "0.25"], rows
    assert rows["row2"][:4] == ["7", "3", "5", "3.0"], rows
    assert float(rows["row2"][4]) != 0.25, rows
    assert "5 methods restored" in err, f"VMDeath did not restore the entry points:\n{err}"
    assert "A fatal error" not in err, err


# ── HTTP control plane ───────────────────────────────────────────────────────

def test_math_live_control_rejects_invalid_commands(tmp_path, ml):
    """Bad commands get a JSON error and leave the state untouched: unknown or
    missing method, out-of-range modes (abs/floor have no SWAPPED mode), a
    non-numeric arg, a non-numeric random value."""
    port = _free_port()
    proc = _start(tmp_path, ml, port)
    try:
        before = _status(port)
        bad = [
            {"method": "nope"},
            {"arg": 1},
            {"method": "setMinMode", "arg": 3},
            {"method": "setMinMode", "arg": -1},
            {"method": "setMinMode"},
            {"method": "setMinMode", "arg": "one"},
            {"method": "setAbsMode", "arg": 2},
            {"method": "setFloorMode", "arg": 2},
            {"method": "setRandomOverride", "enabled": True, "value": "abc"},
            {"method": "setRandomOverride", "value": 0.3},
        ]
        for obj in bad:
            reply = _control(port, obj)
            assert "error" in reply and "ok" not in reply, f"{obj} accepted: {reply}"
        after = _status(port)
        before.pop("calls"), after.pop("calls")
        assert after == before, f"rejected commands changed state: {before} -> {after}"

        assert _control(port, {"method": "setAbsMode", "arg": 1}) == {"ok": True}
        assert _status(port)["abs_mode"] == 1
    finally:
        out, _ = stop(proc)
    assert "A fatal error" not in out, out


def test_math_live_http_routing_and_limits(tmp_path, ml):
    """Routing (404/405/204), request-size limits (413/431), a request whose
    body arrives in a separate TCP segment, and the CSRF guard: a browser POST
    from a foreign Origin is refused, the UI's own origin is accepted."""
    port = _free_port()
    proc = _start(tmp_path, ml, port)
    try:
        status, page = _request(port, "GET", "/")
        assert status == 200 and "math-live" in page
        assert "localhost:7654" not in page, "UI must talk to its own origin, not a fixed port"
        assert _request(port, "GET", "/nope")[0] == 404
        assert _request(port, "GET", "/control")[0] == 405
        assert _request(port, "POST", "/status")[0] == 405
        assert _request(port, "OPTIONS", "/control")[0] == 204
        assert _raw(port, b"POST /control HTTP/1.1\r\nContent-Length: 999999\r\n\r\n")[0] == 413
        assert _raw(port, b"GET /" + b"A" * 20000 + b" HTTP/1.1\r\n\r\n")[0] == 431
        assert _raw(port, b"NONSENSE\r\n\r\n")[0] == 400

        # Body split from the head: the server must wait for Content-Length.
        body = b'{"method":"setMaxMode","arg":1}'
        with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
            s.sendall(b"POST /control HTTP/1.1\r\nContent-Length: %d\r\n\r\n" % len(body))
            time.sleep(0.3)
            s.sendall(body)
            reply = b""
            while chunk := s.recv(4096):  # server closes after the reply
                reply += chunk
            assert reply.endswith(b'{"ok":true}'), reply
        assert _status(port)["max_mode"] == 1

        evil = _request(port, "POST", "/control", b'{"method":"setMinMode","arg":1}',
                        headers=("Origin: https://evil.example",))
        assert evil[0] == 403, evil
        assert _status(port)["min_mode"] == 0, "cross-origin POST must not change state"
        assert _control(port, {"method": "setMinMode", "arg": 1},
                        headers=(f"Origin: http://localhost:{port}",)) == {"ok": True}
        assert _status(port)["min_mode"] == 1
    finally:
        out, _ = stop(proc)
    assert "A fatal error" not in out, out


def test_math_live_http_hostile_inputs_keep_jvm_alive(tmp_path, ml):
    """Remote input must never destabilize the JVM: binary garbage, truncated
    requests, oversized requests, malformed JSON, absurd numbers, non-numeric
    values, empty connects."""
    port = _free_port()
    proc = _start(tmp_path, ml, port)
    probes = [
        b"\x00\xff\xfe" * 300,                                     # binary garbage
        b"GET",                                                    # truncated request line
        b"GET /" + b"A" * 20000 + b" HTTP/1.0\r\n\r\n",            # head longer than buffer
        b"POST /control HTTP/1.1\r\nContent-Length: 4\r\n\r\n{",   # truncated JSON
        b'POST /control HTTP/1.1\r\nContent-Length: 19\r\n\r\n{"method":"boom"}',
        b'POST /control HTTP/1.1\r\n\r\n{"method":"setAbsMode","arg":-21474836499999}',
        b'POST /control HTTP/1.1\r\n\r\n{"method":"setRandomOverride","enabled":true,"value":"abc"}',
        b'POST /control HTTP/1.1\r\nContent-Length: 999999\r\n\r\n',  # huge CL, no body
        b'POST /control HTTP/1.1\r\nContent-Length: -5\r\n\r\n',
    ]
    try:
        for i, payload in enumerate(probes):
            s = socket.create_connection(("127.0.0.1", port), timeout=3)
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
        st = _status(port)
        assert st["abs_mode"] == 0 and st["random_override"] is False, st
    finally:
        stop(proc)


def test_math_live_double_load_two_ports(tmp_path, ml):
    """math-live loaded twice with different ports must serve both ports; the
    library image (and thus the patch state) is shared, so both servers see
    the same modes, and the once-guarded cleanup must not crash at VMDeath."""
    write_sleeper(tmp_path, settle_s=10)
    p1, p2 = _free_port(), _free_port()
    proc = subprocess.Popen(
        ["java", f"-agentpath:{ml}=port={p1}", f"-agentpath:{ml}=port={p2}", "Sleeper.java"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    try:
        wait_for_port(proc, p1)
        wait_for_port(proc, p2)
        _wait_patched(proc, p1)
        assert _status(p2)["patched_methods"] == 5, "instances must share the patch state"
        _control(p1, {"method": "setFloorMode", "arg": 1})
        assert _status(p2)["floor_mode"] == 1
    finally:
        out, _ = stop(proc, timeout=20)
    assert "hs_err" not in out, f"crash with double math-live:\n{out[-2000:]}"
    assert out.count("methods restored") == 1, f"cleanup must run exactly once:\n{out}"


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


def test_math_live_control_plane_race_under_load(tmp_path, ml):
    """Hammer POST /control (mode flips, random override, bogus bodies) while the
    JVM runs a tight Math.* loop whose entry-point stubs are being atomic-swapped
    mid-execution. The swap is a lock-free pointer store into Metaspace, so it
    must be crash-free at the NATIVE level (no hs_err, no signal death). The
    Java process MAY exit early: JDK internals themselves use Math.min/max and
    a "lying" mode legitimately breaks application/JDK code — that is the
    documented contract of the agent, not a bug."""
    mloop = tmp_path / "MLoop.java"
    mloop.write_text(_ML_LOOP_SRC)
    port = _free_port()
    served200 = [0]
    proc = subprocess.Popen(
        ["java", f"-agentpath:{ml}=port={port}", str(mloop)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
    try:
        try:
            wait_for_port(proc, port)
            _wait_patched(proc, port)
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
                     b'{"method":"setAbsMode","arg":1}',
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


def test_math_live_invalid_port_falls_back_to_default(tmp_path, ml):
    """`port=abc`, `port=99999`, `port=-1`, `port=80x` must be rejected with a
    clear message and fall back to the default 7654 — not silently bind port 0
    (ephemeral) or wrap through htons(uint16_t). The JVM stays healthy."""
    try:
        socket.create_connection(("127.0.0.1", 7654), timeout=0.5).close()
        pytest.skip("default port 7654 is in use (a running `make run`?)")
    except OSError:
        pass
    for bad in ("abc", "99999", "-1", "80x"):
        sleeper = write_sleeper(tmp_path, settle_s=20)
        proc = subprocess.Popen(
            ["java", f"-agentpath:{ml}=port={bad}", str(sleeper)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, cwd=tmp_path)
        wait_for_port(proc, 7654)
        _wait_patched(proc, 7654)
        out, _ = stop(proc, timeout=15)
        assert f"invalid port '{bad}'" in out, \
            f"expected an invalid-port warning for '{bad}':\n{out}"
        assert "localhost:7654" in out, \
            f"expected fallback to default port 7654 for bad port '{bad}':\n{out}"
        assert "A fatal error has been detected" not in out, f"crash:\n{out[-1500:]}"


def test_math_live_port_in_use_keeps_jvm_running(tmp_path, ml):
    """If the UI port is taken the agent logs it and the JVM still runs (the
    patches do not depend on the UI)."""
    with socket.socket() as blocker:
        blocker.bind(("127.0.0.1", 0))
        blocker.listen(1)
        port = blocker.getsockname()[1]
        out, code = run(["java", f"-agentpath:{ml}=port={port}", str(write_sleeper(tmp_path, 1))],
                        cwd=tmp_path, timeout=60)
    assert code == 0, out
    assert f"cannot listen on 127.0.0.1:{port}" in out, out
    assert "5 methods restored" in out, out
