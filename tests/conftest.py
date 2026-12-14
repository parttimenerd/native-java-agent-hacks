"""Shared helpers for the per-agent test modules under tests/agents/.

These were split out of the former monolithic tests/test_agents.py. pytest
inserts this file's directory on sys.path when collecting the package, so the
agent modules import the helpers with a plain `from conftest import ...`.
"""
import os
import platform
import socket
import subprocess
import time
from pathlib import Path

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def agent_sources():
    """Return first-party C/C++ translation units that export Agent_OnLoad."""
    root = Path(REPO)
    ignored_parts = {".git", "build", "build-local", "target", "node_modules"}
    sources = []
    for suffix in ("*.c", "*.cc", "*.cpp", "*.cxx"):
        for source in root.rglob(suffix):
            if ignored_parts.intersection(source.relative_to(root).parts):
                continue
            if "Agent_OnLoad(" in source.read_text(errors="replace"):
                sources.append(source)
    return sorted(set(sources))


def lib_ext():
    return "dylib" if platform.system() == "Darwin" else "so"


def run(args, **kwargs):
    kwargs.setdefault("capture_output", True)
    kwargs.setdefault("text", True)
    kwargs.setdefault("timeout", 60)
    r = subprocess.run(args, **kwargs)
    return r.stdout + r.stderr, r.returncode


def assert_no_crash(out, code, what):
    """Universal JVM-stability contract for an agent run: a clean exit (0) or a
    clean refusal (1) are both acceptable — a fatal error / hs_err is not."""
    assert code in (0, 1), f"{what}: jvm exit code {code}:\n{out}"
    assert "A fatal error has been detected" not in out, f"{what} crashed:\n{out}"
    assert "hs_err" not in out, f"{what} wrote hs_err:\n{out}"


def agent(name, lib=None):
    """Path to an agent's shared library. Agents build into <dir>/build/;
    the legacy in-tree location is the fallback. `lib` overrides the library
    base name for directories that ship several agents (npe-stub, tty-capture)."""
    base = lib or os.path.basename(name).replace('-', '_')
    build_lib = f"{REPO}/{name}/build/lib{base}.{lib_ext()}"
    if os.path.exists(build_lib):
        return build_lib
    return f"{REPO}/{name}/lib{base}.{lib_ext()}"


def agent_cp(name):
    """Classpath holding an agent's compiled demo classes (<dir>/build/ when
    present, else the agent directory itself)."""
    cp_build = f"{REPO}/{name}/build"
    return cp_build if os.path.isdir(cp_build) else f"{REPO}/{name}"


def _run_agent_demo(dir_name, class_name, extra_java=None, agent_opts="", timeout=90):
    """Run an agent demo: java -agentpath:<agent>[=opts] -cp <dir> <class>."""
    lib = agent(dir_name)
    cp = agent_cp(dir_name)
    cmd = ["java", f"-agentpath:{lib}{agent_opts}"]
    cmd += extra_java or []
    cmd += ["-cp", cp, class_name]
    return run(cmd, timeout=timeout)


def _gc_supported(gc_flags):
    """Probe JVM support for a collector (-version never fails on a usable one)."""
    _out, code = run(["java", *gc_flags, "-version"], timeout=30)
    return code == 0


import functools

@functools.lru_cache(maxsize=1)
def jdk_major_version():
    """Return the major version of the active JDK (e.g. 21, 25, 26)."""
    out, _ = run(["java", "-version"], timeout=15)
    import re
    m = re.search(r'version "(\d+)', out)
    return int(m.group(1)) if m else 0


# -- process / source-launcher helpers -----------------------------------------


def write_sleeper(directory, settle_s=60):
    """Write the canonical `Sleeper.java` workload into `directory` and return
    its path. Centralised so every agent test shares one byte-identical body."""
    sleeper = Path(directory) / "Sleeper.java"
    sleeper.write_text(
        "public class Sleeper { public static void main(String[] a)"
        " throws Exception { Thread.sleep(%d); } }" % (settle_s * 1000))
    return sleeper


def stop(proc, timeout=15):
    """Terminate a JVM proc, escalating to kill on a slow shutdown. Returns
    (stdout_text, returncode)."""
    proc.terminate()
    try:
        out, _ = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, _ = proc.communicate()
    return out, proc.returncode


# -- HTTP probes (math-live / tty-capture-ws control planes) --------------------


def wait_for_port(proc, port, attempts=200, interval_s=0.05):
    """Poll until a TCP server accepts on 127.0.0.1:`port`, then close. Fails if
    `proc` dies first or the server never listens."""
    for _ in range(attempts):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.3).close()
            return
        except OSError:
            assert proc.poll() is None, \
                f"JVM exited before accepting connections (rc={proc.returncode})"
            time.sleep(interval_s)
    raise AssertionError(f"server never started listening on port {port}")


def post_control(port, body, timeout=1):
    """POST raw bytes to /control; return True iff the reply starts with
    'HTTP/1.1'. Connection-level errors return False (server busy/refused)."""
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        s.sendall(b"POST /control HTTP/1.1\r\nHost: x\r\nContent-Length: "
                  + str(len(body)).encode() + b"\r\n\r\n" + body)
        ok = s.recv(4096).startswith(b"HTTP/1.1")
        s.close()
        return ok
    except OSError:
        return False


def _start_sleeper(tmp_path, agent_spec, port, settle_s=60):
    """Launch `java -agentpath:<agent_spec> Sleeper.java` (source launcher) and
    wait until a TCP server listens on `port`. Returns the proc."""
    sleeper = write_sleeper(tmp_path, settle_s)
    proc = subprocess.Popen(
        ["java", f"-agentpath:{agent_spec}", str(sleeper)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, cwd=tmp_path)
    wait_for_port(proc, port)
    return proc
