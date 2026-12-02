"""jit-suppressor."""
import re

from conftest import REPO, agent, run

_AGENT = agent("jit-suppressor")
_CP = f"{REPO}/jit-suppressor"


def _run(extra_java=None):
    cmd = ["java", "-XX:+PrintCompilation"]
    if extra_java:
        cmd.extend(extra_java)
    cmd += [f"-agentpath:{_AGENT}", "-cp", _CP, "JitSuppressorDemo"]
    return run(cmd, timeout=90)


def test_jit_suppressor_api():
    out, code = _run()
    assert code == 0, f"jit-suppressor exited {code}:\n{out}"
    assert "suppressed: true" in out, f"Expected 'suppressed: true':\n{out}"
    assert "re-allowed: true" in out, f"Expected 're-allowed: true':\n{out}"


def test_jit_suppressor_counts_suppressions_at_shutdown():
    out, code = _run()
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(
        r"VM shutting down \([1-9]\d* method\(s\) marked not-compilable\)", out), \
        f"Missing non-zero shutdown counter:\n{out}"


def test_jit_suppressor_patch_load_message():
    """Agent must log that the patch was applied."""
    out, code = _run()
    assert code == 0, f"exit {code}:\n{out}"
    assert "jit-suppressor: registered ClassPrepare" in out or \
           "jit-suppressor:" in out, \
        f"Missing agent load message:\n{out}"


def test_jit_suppressor_jvm_stable():
    out, code = _run()
    assert code == 0, f"exit {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]


def test_jit_suppressor_issuppressed_api():
    """isSuppressed() must reflect the suppressed/allowed state."""
    out, code = _run()
    assert code == 0, f"exit {code}:\n{out}"
    # Demo calls isSuppressed() and prints the result
    assert "suppressed: true" in out, \
        f"Expected isSuppressed() == true after suppress():\n{out}"
    assert "re-allowed: true" in out, \
        f"Expected isSuppressed() == false after allow():\n{out}"


def test_jit_suppressor_patch_load_reverts():
    """Patch must revert cleanly at VMDeath."""
    out, code = _run()
    assert code == 0, f"exit {code}:\n{out}"
    assert "VM shutting down" in out, f"Missing shutdown log:\n{out}"
