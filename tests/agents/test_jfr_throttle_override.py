"""experiments/jfr-throttle-override."""
import re

from conftest import _run_agent_demo

def test_jfr_throttle_override_patches_and_reverts():
    out, code = _run_agent_demo("experiments/jfr-throttle-override", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "jfr-throttle-override: JfrEventThrottler::next_window_params" in out, \
        f"Missing patch log:\n{out}"
    assert re.search(r"\d+ window boundaries intercepted; patch reverted", out), \
        f"Missing VMDeath revert log:\n{out}"
    assert "Demo done." in out, out
