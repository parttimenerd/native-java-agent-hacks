"""experiments/suspend-immunity — SuspendThreadHandshake::do_thread vtable drop.

The demo is run once per module (it takes ~1 s) and every behavioural
assertion inspects that shared output; option / lifecycle tests run their own
JVMs.
"""
import re

import pytest

from conftest import agent, agent_cp, assert_no_crash, run, write_sleeper

_D = "experiments/suspend-immunity"


def _run_demo(agent_opts="", extra_java=None):
    lib = agent(_D)
    spec = f"{lib}={agent_opts}" if agent_opts else lib
    cmd = ["java", *(extra_java or []), f"-agentpath:{spec}", "-cp", agent_cp(_D), "Demo"]
    return run(cmd, timeout=120)


@pytest.fixture(scope="module")
def demo():
    out, code = _run_demo()
    assert_no_crash(out, code, "suspend-immunity demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    return out


def test_demo_passes(demo):
    assert "DEMO-PASS" in demo, f"Expected DEMO-PASS:\n{demo}"


def test_patch_applied_at_load(demo):
    assert "SuspendThreadHandshake::do_thread patched" in demo, \
        f"Expected patch-applied message:\n{demo}"


def test_immune_thread_keeps_running(demo):
    """The immune thread's counter must advance while it is 'suspended'."""
    m = re.search(r"immune thread: \d+ -> \d+\s+advances=(\d+)\s+kept running: (true|false)", demo)
    assert m, f"immune thread status line missing:\n{demo}"
    assert m.group(2) == "true" and int(m.group(1)) > 0, \
        f"Immune thread did not keep running:\n{demo}"


def test_normal_thread_freezes(demo):
    """The non-immune thread goes through the original do_thread and freezes."""
    m = re.search(r"normal thread: \d+ -> \d+\s+advances=(\d+)\s+frozen: (true|false)", demo)
    assert m, f"normal thread status line missing:\n{demo}"
    assert m.group(2) == "true" and int(m.group(1)) == 0, \
        f"Normal thread was not frozen by JVMTI suspend:\n{demo}"


def test_normal_suspend_and_resume_succeed(demo):
    assert "SuspendThread(normal) -> JVMTI_ERROR_NONE(0)" in demo, demo
    assert "ResumeThread(normal)  -> JVMTI_ERROR_NONE(0)" in demo, demo


def test_immune_suspend_is_caller_visible(demo):
    """README 'Limitations': the dropped handshake never reports did_suspend(),
    so the caller sees THREAD_SUSPENDED / THREAD_NOT_SUSPENDED, not NONE."""
    assert "SuspendThread(immune) -> JVMTI_ERROR_THREAD_SUSPENDED(14)" in demo, demo
    assert "ResumeThread(immune)  -> JVMTI_ERROR_THREAD_NOT_SUSPENDED(13)" in demo, demo


def test_exactly_one_handshake_dropped(demo):
    drops = re.findall(r"dropped SuspendThreadHandshake #(\d+) on immune thread", demo)
    assert drops == ["1"], f"Expected exactly one dropped handshake, got {drops}:\n{demo}"


def test_vmdeath_counters(demo):
    """At VMDeath: one suspend dropped (immune), one forwarded (normal)."""
    m = re.search(r"patch reverted on VMDeath \((\d+) blocked, (\d+) forwarded\)", demo)
    assert m, f"Expected revert-on-VMDeath summary:\n{demo}"
    assert (int(m.group(1)), int(m.group(2))) == (1, 1), f"counters wrong:\n{demo}"
    assert "VtablePatch: reverted" in demo, demo


def test_immunity_cleared_on_thread_end(demo):
    """ThreadEnd of the immune worker drops the stored JavaThread* so a recycled
    address can never inherit immunity; clearImmunity() is logged as well."""
    assert re.search(r"immune thread 0x[0-9a-f]+ died — immunity cleared", demo), demo
    assert "suspend-immunity: immunity cleared" in demo, demo


def test_quiet_mode_silences_agent_including_hot_path():
    """quiet must silence HP_INFO and the write(2)-based drop notice from the
    handshake hot path, while the demo itself still passes."""
    out, code = _run_demo("quiet")
    assert code == 0, f"exit {code}:\n{out}"
    assert "DEMO-PASS" in out, out
    assert "[hotpatch]" not in out, f"quiet leaked agent output:\n{out}"


def test_agent_without_demo_class_is_inert_and_reverts(tmp_path):
    """On an app without the Demo natives nothing is ever immune: the agent must
    load, forward nothing unusual, and revert with zero drops."""
    write_sleeper(tmp_path, settle_s=0)
    out, code = run(["java", f"-agentpath:{agent(_D)}", str(tmp_path / "Sleeper.java")],
                    cwd=str(tmp_path), timeout=60)
    assert_no_crash(out, code, "suspend-immunity on Sleeper")
    assert code == 0, out
    assert re.search(r"patch reverted on VMDeath \(0 blocked, \d+ forwarded\)", out), out


def test_double_load_refused_cleanly(tmp_path):
    """The second Agent_OnLoad must bail out — either the can_suspend capability
    is refused or the verified slot scan finds its own replacement in the slot
    — and the JVM must refuse startup cleanly, not crash or double-patch."""
    write_sleeper(tmp_path, settle_s=0)
    lib = agent(_D)
    out, code = run(["java", f"-agentpath:{lib}", f"-agentpath:{lib}",
                     str(tmp_path / "Sleeper.java")], cwd=str(tmp_path), timeout=60)
    assert_no_crash(out, code, "suspend-immunity double load")
    assert code == 1, f"double load should fail VM init:\n{out}"
    assert "vtable patch failed" in out or "AddCapabilities failed" in out, out
    assert "agent library failed Agent_OnLoad" in out, out
