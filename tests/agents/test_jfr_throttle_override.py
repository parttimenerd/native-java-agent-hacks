"""experiments/jfr-throttle-override — JfrEventThrottler::next_window_params vtable patch.

The Demo records jdk.ObjectAllocationSample at throttle=100/s while allocating
64 KiB arrays, and prints ALLOC-SAMPLES=<n>. The agent must let far more than
the throttle budget through; without it JFR enforces the budget.
"""
import re

from conftest import _run_agent_demo, agent, agent_cp, assert_no_crash, run

DIR = "experiments/jfr-throttle-override"


def _samples(out):
    m = re.search(r"ALLOC-SAMPLES=(\d+) budget=(\d+)", out)
    assert m, f"Missing ALLOC-SAMPLES line:\n{out}"
    return int(m.group(1)), int(m.group(2))


def test_patches_and_reverts():
    out, code = _run_agent_demo(DIR, "Demo")
    assert_no_crash(out, code, "jfr-throttle-override")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(r"JfrEventThrottler::next_window_params patched at slot \d+", out), \
        f"Missing patch log:\n{out}"
    assert "window #1 -> pinning to 1M samples/1ms window" in out, out
    m = re.search(r"(\d+) window boundaries intercepted; patch reverted", out)
    assert m and int(m.group(1)) >= 1, f"Missing VMDeath revert log:\n{out}"
    assert "DEMO-PASS" in out and "Demo done." in out, out


def test_throttle_is_overridden_compared_to_baseline():
    """Same workload with and without the agent: the agent run must keep
    several times more throttled events than the no-agent baseline."""
    base_out, code = run(["java", "-cp", agent_cp(DIR), "Demo", "--no-assert"], timeout=90)
    assert code == 0, base_out
    baseline, budget = _samples(base_out)
    # JFR's throttler targets the budget; allow generous slack for windowing.
    assert baseline <= 3 * budget, \
        f"baseline should be throttled to ~{budget} samples, got {baseline}:\n{base_out}"

    out, code = _run_agent_demo(DIR, "Demo", agent_opts="=quiet")
    assert code == 0, out
    overridden, _ = _samples(out)
    assert overridden > 3 * max(baseline, budget), \
        f"agent run kept {overridden} samples vs baseline {baseline} (budget {budget})"


def test_quiet_option_suppresses_window_log():
    out, code = _run_agent_demo(DIR, "Demo", agent_opts="=quiet")
    assert code == 0, out
    assert "[hotpatch]" not in out, f"quiet should silence agent logs:\n{out}"
    assert "DEMO-PASS" in out, out


def test_harmless_without_jfr(tmp_path):
    """No recording at all: the patched throttler is never consulted."""
    src = tmp_path / "NoJfr.java"
    src.write_text("public class NoJfr { public static void main(String[] a) {"
                   " System.out.println(\"NoJfr done\"); } }")
    out, code = run(["java", f"-agentpath:{agent(DIR)}", str(src)], timeout=60)
    assert_no_crash(out, code, "jfr-throttle-override without JFR")
    assert code == 0 and "NoJfr done" in out, out
    assert "0 window boundaries intercepted; patch reverted" in out, out
