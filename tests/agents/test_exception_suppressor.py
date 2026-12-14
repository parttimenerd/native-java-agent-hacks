"""experiments/exception-suppressor — AsyncExceptionHandshake::do_thread drop.

The suppressor + injector demo (~3.5 s) runs once per module; each behavioural
assertion inspects the shared output.
"""
import re

import pytest

from conftest import agent, agent_cp, assert_no_crash, run, write_sleeper

_D = "experiments/exception-suppressor"
_LIB = agent(_D)
_INJ = agent(_D, lib="injector")
_INJECTED = ["RuntimeException", "IllegalStateException", "NullPointerException",
             "OutOfMemoryError", "StackOverflowError"]


def _run_demo(*agent_specs):
    cmd = ["java", *(f"-agentpath:{s}" for s in agent_specs), "-cp", agent_cp(_D), "Demo"]
    return run(cmd, timeout=90)


@pytest.fixture(scope="module")
def demo():
    out, code = _run_demo(_LIB, _INJ)
    assert_no_crash(out, code, "exception-suppressor demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    return out


def test_victim_survives_all_injections(demo):
    assert "[victim] survived all injections" in demo, demo
    assert "DEMO-PASS" in demo, f"Suppression failed:\n{demo}"
    assert "DEMO-FAIL" not in demo, demo


def test_injector_fired_every_exception_type(demo):
    """Each StopThread must have been accepted by JVMTI (otherwise the
    suppressor would be tested against nothing)."""
    for exc in _INJECTED:
        assert f"[injector] StopThread(java/lang/{exc}): OK" in demo, \
            f"{exc} was not injected:\n{demo}"


def test_counter_exact(demo):
    """The revert log must report exactly 5 suppressions — one per injection."""
    m = re.search(r"(\d+) exception\(s\) suppressed; patch reverted", demo)
    assert m, f"expected counter line not found:\n{demo}"
    assert int(m.group(1)) == len(_INJECTED), f"expected 5 suppressions:\n{demo}"


def test_patch_applied_and_reverted(demo):
    assert "AsyncExceptionHandshake::do_thread patched" in demo, demo
    assert "exception-suppressor: 1 patches reverted" in demo, demo


def test_injector_only_fails():
    """Without the suppressor the victim receives the async exception and fails."""
    out, code = _run_demo(_INJ)
    assert_no_crash(out, code, "injector only")
    assert code != 0, f"injector-only run unexpectedly succeeded:\n{out}"
    assert not re.search(r"^DEMO-PASS$", out, re.M), out
    assert "DEMO-FAIL: victim caught java.lang.RuntimeException" in out, out


def test_suppressor_only_counts_zero_and_reverts():
    """No injector → nothing to suppress: the demo passes, the counter is 0 and
    the patch is still reverted on VMDeath."""
    out, code = _run_demo(_LIB)
    assert_no_crash(out, code, "suppressor only")
    assert code == 0, f"suppressor-only run failed (exit {code}):\n{out}"
    assert "DEMO-PASS" in out, out
    assert "0 exception(s) suppressed; patch reverted" in out, out


def test_quiet_mode_silences_agent():
    out, code = _run_demo(f"{_LIB}=quiet", _INJ)
    assert code == 0, f"exit {code}:\n{out}"
    assert "DEMO-PASS" in out, out
    assert "[hotpatch]" not in out, f"quiet leaked agent output:\n{out}"


def test_double_load_refused_cleanly(tmp_path):
    """Loading the suppressor twice: the second Agent_OnLoad finds its own
    replacement in the slot, so the verified scan fails and the JVM refuses
    to start — cleanly, without a crash."""
    write_sleeper(tmp_path, settle_s=0)
    out, code = run(["java", f"-agentpath:{_LIB}", f"-agentpath:{_LIB}",
                     str(tmp_path / "Sleeper.java")], cwd=str(tmp_path), timeout=60)
    assert_no_crash(out, code, "double load")
    assert code == 1, f"double load should fail VM init:\n{out}"
    assert "vtable patch failed" in out, out
    assert "agent library failed Agent_OnLoad" in out, out
