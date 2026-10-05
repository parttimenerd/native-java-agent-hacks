"""jit-suppressor."""
import re

from conftest import REPO, agent, run

def test_jit_suppressor_api():
    out, code = run([
        "java", "-XX:+PrintCompilation",
        f"-agentpath:{REPO}/jit-suppressor/libjit_suppressor.dylib",
        "-cp", f"{REPO}/jit-suppressor", "JitSuppressorDemo",
    ], timeout=90)
    assert code == 0, f"jit-suppressor exited {code}:\n{out}"
    assert "suppressed: true" in out, f"Expected 'suppressed: true':\n{out}"
    assert "re-allowed: true" in out, f"Expected 're-allowed: true':\n{out}"


def test_jit_suppressor_counts_suppressions_at_shutdown():
    out, code = run([
        "java", "-XX:+PrintCompilation",
        f"-agentpath:{agent('jit-suppressor')}",
        "-cp", f"{REPO}/jit-suppressor", "JitSuppressorDemo",
    ], timeout=90)
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(
        r"VM shutting down \([1-9]\d* method\(s\) marked not-compilable\)", out), \
        f"Missing non-zero shutdown counter:\n{out}"
