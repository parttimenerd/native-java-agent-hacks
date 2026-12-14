"""instruction-hooks: interpreter dispatch-table hook + loopback HTTP panel."""
import contextlib
import http.client
import json
import re
import socket
import subprocess
import time

import pytest

from conftest import REPO, agent, agent_cp, assert_no_crash, run

IH = "experiments/instruction-hooks"
IH_DIR = f"{REPO}/{IH}"

DRIVER = """
public class HookDriver {
    static long loop(int n) {
        long s = 0;
        for (int i = 0; i < n; i++) s += i + 1;
        return s;
    }
    public static void main(String[] a) throws Exception {
        if (a[0].equals("serve")) {
            // Keep interpreting iadd in the background so panel hooks can fire;
            // exit when stdin closes.
            Thread t = new Thread(() -> {
                while (true) {
                    loop(1000);
                    try { Thread.sleep(5); } catch (InterruptedException e) { return; }
                }
            });
            t.setDaemon(true);
            t.start();
            System.out.println("READY");
            System.out.flush();
            while (System.in.read() != -1) { }
            return;
        }
        if (a[0].equals("exit-hooked")) {
            // Leave a hook installed: VMDeath must revert it.
            System.out.println("hooked=" + InstructionHooks.hook("iadd"));
            loop(1000);
            return;
        }
        System.out.println("unknown=" + InstructionHooks.hook("no_such_bytecode"));
        System.out.println("unknownCount=" + InstructionHooks.count("no_such_bytecode"));
        boolean ok = InstructionHooks.hook("iadd");
        System.out.println("hooked=" + ok);
        if (!ok) return;
        long r = loop(100000);
        long c1 = InstructionHooks.count("iadd");
        System.out.println("result=" + r);
        System.out.println("c1=" + c1);
        InstructionHooks.unhookAll();
        long c2 = InstructionHooks.count("iadd");
        loop(100000);
        long c3 = InstructionHooks.count("iadd");
        System.out.println("c2=" + c2);
        System.out.println("c3=" + c3);
        System.out.println("rehook=" + InstructionHooks.hook("iadd"));
        loop(1000);
        System.out.println("c4=" + InstructionHooks.count("iadd"));
        InstructionHooks.unhookAll();
    }
}
"""


@pytest.fixture(scope="module")
def driver(tmp_path_factory):
    out, code = run(["make", "-C", IH_DIR, "all"], timeout=180)
    assert code == 0, f"instruction-hooks build failed:\n{out}"
    d = tmp_path_factory.mktemp("ih_driver")
    (d / "HookDriver.java").write_text(DRIVER)
    out, code = run(["javac", "-cp", agent_cp(IH), "-d", str(d), str(d / "HookDriver.java")])
    assert code == 0, f"javac failed:\n{out}"
    return d


def _java(driver, opts, *args, **kw):
    return run(["java", "-Xint", f"-agentpath:{agent(IH)}={opts}",
                "-cp", f"{agent_cp(IH)}:{driver}", "HookDriver", *args], **kw)


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _kv(out):
    return dict(re.findall(r"^(\w+)=(\S+)$", out, re.M))


def test_hook_fires_and_unhook_stops_counting(driver):
    out, code = _java(driver, f"quiet,port={_free_port()}", "count", timeout=90)
    assert_no_crash(out, code, "instruction-hooks")
    kv = _kv(out)
    assert kv.get("unknown") == "false", out
    assert kv.get("unknownCount") == "-1", out
    assert kv.get("hooked") == "true", f"iadd hook not installed:\n{out}"
    assert kv["result"] == str(sum(range(1, 100001))), f"arithmetic corrupted:\n{out}"
    c1, c2, c3, c4 = (int(kv[k]) for k in ("c1", "c2", "c3", "c4"))
    assert c1 >= 100000, f"hook fired too rarely for 100k iadd:\n{out}"
    assert c3 == c2, f"count kept growing after unhookAll ({c2} -> {c3}):\n{out}"
    assert kv["rehook"] == "true", out
    assert c4 > c3, f"re-hook after unhookAll did not fire:\n{out}"


def test_invalid_port_option_fails_jvm_start(driver):
    for bad in ("port=abc", "port=0", "port=70000", "port=80x", "port=", "quiet,port=-1"):
        out, code = _java(driver, bad, "count", timeout=60)
        assert code != 0, f"JVM started with invalid option {bad}:\n{out}"
        assert "hooked=" not in out, f"driver ran with invalid option {bad}:\n{out}"


def _req(port, method, path, host=None):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    c.putrequest(method, path, skip_host=True)
    if host != "":
        c.putheader("Host", host or f"127.0.0.1:{port}")
    c.endheaders()
    r = c.getresponse()
    body = r.read().decode(errors="replace")
    c.close()
    return r.status, body


def _raw_status(port, payload):
    """Send raw bytes; return the HTTP status code, or None if the server
    closed without replying."""
    with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
        s.sendall(payload)
        reply = b""
        try:
            while chunk := s.recv(4096):
                reply += chunk
        except OSError:
            pass
    return int(reply.split()[1]) if reply.startswith(b"HTTP/1.1 ") else None


def _entry(port, op):
    status, body = _req(port, "GET", "/instructions")
    assert status == 200, body
    entry = [e for e in json.loads(body) if e["name"] == op]
    assert entry, f"{op} missing from /instructions"
    return entry[0]


def _hooked(port, op):
    return _entry(port, op)["hooked"]


@contextlib.contextmanager
def _serving(driver, opts="quiet"):
    """Run HookDriver in serve mode with the panel on a free port; yields
    (port, token). On exit closes stdin and asserts a clean JVM exit."""
    port = _free_port()
    p = subprocess.Popen(
        ["java", "-Xint", f"-agentpath:{agent(IH)}={opts},port={port}",
         "-cp", f"{agent_cp(IH)}:{driver}", "HookDriver", "serve"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    out = ""
    try:
        assert p.stdout.readline().strip() == "READY"
        status, page = None, None
        for _ in range(50):
            try:
                status, page = _req(port, "GET", "/")
                break
            except OSError:
                time.sleep(0.2)
        assert status == 200, "panel did not come up"
        yield port, re.search(r"token=([0-9a-f]{32})", page).group(1)
    finally:
        p.stdin.close()
        p.stdin = None
        try:
            out = p.communicate(timeout=30)[0]
        except subprocess.TimeoutExpired:
            p.kill()
            out = p.communicate()[0]
    assert p.returncode == 0, f"serve JVM exited {p.returncode}:\n{out}"
    assert_no_crash(out, p.returncode, "instruction-hooks serve")


def test_panel_security_and_hook_toggle(driver):
    with _serving(driver) as (port, token):
        assert not _hooked(port, "iadd")

        # wrong Host (DNS rebinding) is rejected even for plain GETs
        assert _req(port, "GET", "/", host=f"evil.example:{port}")[0] == 403
        assert _req(port, "GET", "/", host="127.0.0.1:1")[0] == 403
        assert _req(port, "GET", "/", host="")[0] == 403  # no Host at all
        # state change needs POST
        assert _req(port, "GET", "/hook?op=iadd")[0] == 405
        assert _req(port, "GET", f"/hook?op=iadd&token={token}")[0] == 405
        # missing / wrong token
        assert _req(port, "POST", "/hook?op=iadd")[0] == 403
        assert _req(port, "POST", f"/hook?op=iadd&token={'0' * 32}")[0] == 403
        assert _req(port, "POST", f"/hook?op=iadd&token={token[:16]}")[0] == 403
        # right token, wrong Host
        assert _req(port, "POST", f"/hook?op=iadd&token={token}",
                    host=f"evil.example:{port}")[0] == 403
        assert not _hooked(port, "iadd"), "rejected requests must not hook"

        # accepted: token + loopback Host (both accepted spellings)
        assert _req(port, "POST", f"/hook?op=iadd&token={token}")[0] == 303
        assert _hooked(port, "iadd")
        assert _req(port, "POST", f"/unhook?op=iadd&token={token}",
                    host=f"localhost:{port}")[0] == 303
        assert not _hooked(port, "iadd")
        assert _req(port, "POST", f"/hook?op=bogus&token={token}")[0] == 404
        assert _req(port, "GET", "/nope")[0] == 404


def test_panel_hook_fires_and_unhook_stops(driver):
    """A hook added through the panel really counts executions of the
    background workload; after unhook the count freezes."""
    with _serving(driver) as (port, token):
        before = _entry(port, "iadd")["count"]
        assert _req(port, "POST", f"/hook?op=iadd&token={token}")[0] == 303
        deadline = time.time() + 10
        while _entry(port, "iadd")["count"] <= before and time.time() < deadline:
            time.sleep(0.1)
        assert _entry(port, "iadd")["count"] > before, "panel hook never fired"
        assert _req(port, "POST", f"/unhook?op=iadd&token={token}")[0] == 303
        frozen = _entry(port, "iadd")["count"]
        time.sleep(0.5)
        assert _entry(port, "iadd")["count"] == frozen, "count kept growing after unhook"


def test_panel_rejects_malformed_requests(driver):
    """Malformed input gets a 4xx (or a silent close), never a crash, and the
    panel keeps serving afterwards."""
    with _serving(driver) as (port, token):
        assert _req(port, "POST", f"/hook?token={token}")[0] == 400           # missing op
        assert _req(port, "POST", f"/hook?op=i%20add&token={token}")[0] == 400  # bad chars
        assert _req(port, "POST", f"/hook?op=&token={token}")[0] == 400
        assert _raw_status(port, b"GARBAGE\r\n\r\n") == 400
        assert _raw_status(port, b"GET /\r\n\r\n") == 400
        assert _raw_status(port, b"\x00\xff" * 3000) is None   # head never ends: dropped
        assert _raw_status(port, b"GET / HTTP/1.1\r\n") is None  # truncated: times out
        socket.create_connection(("127.0.0.1", port), timeout=5).close()
        assert not _hooked(port, "iadd")
        assert _req(port, "GET", "/")[0] == 200


def test_vmdeath_reverts_installed_hooks(driver):
    """A hook left installed at exit is reverted by the VMDeath cleanup."""
    out, code = _java(driver, f"port={_free_port()}", "exit-hooked", timeout=90)
    assert_no_crash(out, code, "instruction-hooks exit-hooked")
    assert code == 0, out
    assert "hooked=true" in out, out
    assert "unhooked bytecode" in out and "(iadd)" in out, f"iadd hook not reverted:\n{out}"
    assert "dispatch tables restored" in out, out
