"""interrupt-suppressor — Method* entry surgery demo on Thread.interrupt()."""
import re

from conftest import REPO, agent, run


def test_interrupt_suppressor_suppresses():
    """Thread.interrupt() must not throw InterruptedException or set the flag."""
    out, code = run([
        "java", "-Xint",
        f"-agentpath:{agent('interrupt-suppressor')}",
        "-cp", f"{REPO}/interrupt-suppressor", "InterruptDemo",
    ], timeout=30)
    assert code == 0, f"interrupt-suppressor exited {code}:\n{out}"
    assert "INTERRUPT-SUPPRESSOR-DONE" in out, f"Demo did not finish:\n{out}"
    assert "DEMO-FAIL" not in out, f"Suppression failed:\n{out}"


def test_interrupt_suppressor_patch_message():
    """Agent must log 'Thread.interrupt() patched' on VMInit."""
    out, code = run([
        "java", "-Xint",
        f"-agentpath:{agent('interrupt-suppressor')}",
        "-cp", f"{REPO}/interrupt-suppressor", "InterruptDemo",
    ], timeout=30)
    assert "Thread.interrupt() patched" in out, f"Patch message missing:\n{out}"


def test_interrupt_suppressor_reverts_on_vmdeath():
    """Agent must log 'reverted after N interrupt() calls suppressed'."""
    out, code = run([
        "java", "-Xint",
        f"-agentpath:{agent('interrupt-suppressor')}",
        "-cp", f"{REPO}/interrupt-suppressor", "InterruptDemo",
    ], timeout=30)
    assert re.search(r"reverted after [1-9][0-9]* interrupt\(\) calls suppressed", out), \
        f"Expected revert message:\n{out}"


def test_interrupt_suppressor_jvm_stable():
    """No fatal crash logs."""
    out, code = run([
        "java", "-Xint",
        f"-agentpath:{agent('interrupt-suppressor')}",
        "-cp", f"{REPO}/interrupt-suppressor", "InterruptDemo",
    ], timeout=30)
    assert "A fatal error has been detected" not in out, f"JVM crashed:\n{out}"
    assert "hs_err" not in out, f"hs_err written:\n{out}"
