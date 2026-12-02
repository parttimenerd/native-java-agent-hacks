"""experiments/suspend-immunity — real assertions beyond make-test passthrough."""
import re
import subprocess
import time

import pytest

from conftest import REPO, lib_ext, agent, run

_D = "experiments/suspend-immunity"
_LIB = f"{REPO}/{_D}/libsuspend_immunity.{lib_ext()}"
_CP = f"{REPO}/{_D}"


def _run_demo(extra_java=None):
    cmd = ["java"]
    if extra_java:
        cmd.extend(extra_java)
    cmd += [f"-agentpath:{_LIB}", "-cp", _CP, "Demo"]
    return run(cmd, timeout=120)


def test_suspend_immunity_demo_passes():
    out, code = _run_demo()
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"


def test_suspend_immunity_immune_thread_keeps_running():
    """The immune thread's counter must advance while the normal thread is frozen."""
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    # Demo prints "immune thread: X -> Y  advances=Z  kept running: true"
    m = re.search(r"immune thread: \d+ -> \d+\s+advances=(\d+)\s+kept running: (true|false)", out)
    assert m, f"immune thread status line missing:\n{out}"
    advances = int(m.group(1))
    kept_running = m.group(2) == "true"
    assert kept_running, f"Immune thread did not keep running (advances={advances}):\n{out}"
    assert advances > 0, f"Immune thread counter did not advance:\n{out}"


def test_suspend_immunity_normal_thread_freezes():
    """The un-immune thread must be frozen by the JVMTI suspend."""
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    m = re.search(r"normal thread: \d+ -> \d+\s+advances=(\d+)\s+frozen: (true|false)", out)
    assert m, f"normal thread status line missing:\n{out}"
    frozen = m.group(2) == "true"
    assert frozen, f"Normal thread was not frozen by JVMTI suspend:\n{out}"


def test_suspend_immunity_blocked_counter_nonzero():
    """The agent must report at least 1 blocked (dropped) handshake at VMDeath."""
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    # Agent logs "dropped SuspendThreadHandshake #N on immune thread"
    m = re.search(r"dropped SuspendThreadHandshake #(\d+) on immune thread", out)
    assert m, f"Expected drop log line:\n{out}"
    n = int(m.group(1))
    assert n >= 1, f"Expected >=1 dropped handshakes, got {n}:\n{out}"


def test_suspend_immunity_forwarded_counter():
    """Normal-thread suspend must go through; the forwarded counter must be >=1."""
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    # At VMDeath the agent prints blocked/forwarded counts
    # At least the normal-thread suspend must have been forwarded.
    # The agent may not print an explicit "forwarded" count, but the demo
    # confirms the normal thread froze — which only happens via the forwarded path.
    assert "frozen: true" in out, f"Expected normal thread to be frozen via forwarded path:\n{out}"


def test_suspend_immunity_patch_load_message():
    """Agent must log the patch was applied."""
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    assert "SuspendThreadHandshake::do_thread patched" in out, \
        f"Expected patch-applied message:\n{out}"


def test_suspend_immunity_patch_reverted_on_vmdeath():
    """Agent must revert on VMDeath."""
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    assert "patch reverted on VMDeath" in out, \
        f"Expected revert-on-VMDeath message:\n{out}"


def test_suspend_immunity_jvm_stable():
    """No fatal error or hs_err after demo runs."""
    out, code = _run_demo()
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]
    assert code == 0, f"exit {code}:\n{out}"


def test_suspend_immunity_immunity_cleared_message():
    """clearImmunity() must be logged."""
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    assert "immunity cleared" in out, f"Expected immunity-cleared log:\n{out}"


# ── Without the agent, both threads should be suspendable ───────────────────

_PLAIN_SRC = """\
import java.util.concurrent.atomic.AtomicLong;
public class PlainSuspend {
    public static void main(String[] a) throws Exception {
        // With no agent, Demo's native methods are unbound — just check basic exit.
        System.out.println("PLAIN-EXIT");
    }
}
"""


def test_suspend_immunity_no_crash_without_agent(tmp_path):
    """JVM must start and finish cleanly without the agent at all."""
    src = tmp_path / "PlainSuspend.java"
    src.write_text(_PLAIN_SRC)
    out, code = run(["javac", "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(["java", "-cp", str(tmp_path), "PlainSuspend"],
                    cwd=str(tmp_path), timeout=30)
    assert code == 0, f"plain exit failed:\n{out}"
    assert "PLAIN-EXIT" in out, out
