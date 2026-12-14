"""interrupt-suppressor — Method* entry surgery on Thread.interrupt().

The agent patches the interpreter entry point of Thread.interrupt() to a
counting no-op, so it requires -Xint (a JIT-compiled caller would bypass the
patched entry). All runs below force -Xint.
"""
import re

from conftest import agent, agent_cp, run

_AGENT = agent("interrupt-suppressor")
_CP = agent_cp("interrupt-suppressor")


def _run_demo(timeout=30):
    return run([
        "java", "-Xint", f"-agentpath:{_AGENT}", "-cp", _CP, "InterruptDemo",
    ], timeout=timeout)


def test_interrupt_suppressor_suppresses():
    """Thread.interrupt() must not throw InterruptedException or set the flag."""
    out, code = _run_demo()
    assert code == 0, f"interrupt-suppressor exited {code}:\n{out}"
    assert "INTERRUPT-SUPPRESSOR-DONE" in out, f"Demo did not finish:\n{out}"
    assert "DEMO-FAIL" not in out, f"Suppression failed:\n{out}"


def test_interrupt_suppressor_patch_message():
    """Agent must log 'Thread.interrupt() patched' on VMInit."""
    out, _code = _run_demo()
    assert "Thread.interrupt() patched" in out, f"Patch message missing:\n{out}"


def test_interrupt_suppressor_reverts_with_suppression_count():
    """On VMDeath the agent must revert and report how many interrupt() calls
    it swallowed. The demo fires exactly 5, so the count must be >= 5."""
    out, _code = _run_demo()
    m = re.search(r"reverted after (\d+) interrupt\(\) calls suppressed", out)
    assert m, f"Expected revert message:\n{out}"
    assert int(m.group(1)) >= 5, \
        f"expected >= 5 suppressed interrupts (demo fires 5), got {m.group(1)}:\n{out}"


def test_interrupt_suppressor_jvm_stable():
    """No fatal crash logs."""
    out, _code = _run_demo()
    assert "A fatal error has been detected" not in out, f"JVM crashed:\n{out}"
    assert "hs_err" not in out, f"hs_err written:\n{out}"
