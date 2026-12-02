"""allocation-tracker (G1 allocation hooks)."""
import re

import pytest

from conftest import _run_agent_demo, _gc_supported

def test_allocation_tracker_prints_stats():
    out, code = _run_agent_demo("experiments/allocation-tracker", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(r"patched G1CollectedHeap::mem_allocate", out), \
        f"Expected mem_allocate patch confirmation:\n{out}"
    assert "successfully patched G1CollectedHeap::allocate_new_tlab()" in out, \
        f"Expected allocate_new_tlab patch confirmation:\n{out}"
    assert "allocation_tracker statistics (VMDeath):" in out, \
        f"Missing stats dump (VMDeath cleanup path):\n{out}"
    # The demo must produce non-zero counts on BOTH allocation paths — a
    # zero here means the patch is installed but intercepting nothing.
    assert re.search(r"slow-path \(mem_allocate\) allocations: [1-9]", out), out
    assert re.search(r"TLAB refills \(allocate_new_tlab\): *[1-9]", out), out
    assert "PASS: allocation-tracker demo completed" in out, out


def test_allocation_tracker_quiet_mode_suppresses_agent_output():
    out, code = _run_agent_demo("experiments/allocation-tracker", "Demo", agent_opts="=quiet")
    assert code == 0, f"quiet run exited {code}:\n{out}"
    assert "[hotpatch]" not in out, f"quiet mode leaked agent log lines:\n{out}"
    # The Java-side PASS line is independent of agent verbosity
    assert "PASS: allocation-tracker demo completed" in out, out


def test_allocation_tracker_survives_serial_gc():
    """With a non-G1 collector the G1 hooks never fire, but the agent must not
    crash the JVM and the demo must still complete."""
    out, code = _run_agent_demo(
        "experiments/allocation-tracker", "Demo", extra_java=["-Xmx128m", "-XX:+UseSerialGC"])
    assert code == 0, f"SerialGC run exited {code}:\n{out}"
    assert "PASS: allocation-tracker demo completed" in out, out


def test_allocation_tracker_survives_zgc():
    """Same resilience guarantee under ZGC: the G1-specific hooks never fire,
    patches still revert on VMDeath, demo completes."""
    if not _gc_supported(["-XX:+UseZGC"]):
        pytest.skip("ZGC not available in this JVM")
    out, code = _run_agent_demo(
        "experiments/allocation-tracker", "Demo", extra_java=["-Xmx128m", "-XX:+UseZGC"])
    assert code == 0, f"ZGC run exited {code}:\n{out}"
    assert "PASS: allocation-tracker demo completed" in out, out
    assert "patches reverted" in out, f"VMDeath revert marker missing:\n{out}"


def test_allocation_tracker_survives_epsilon_gc():
    """Epsilon GC never collects — the G1-GC-frequency hooks can't fire; the
    agent must stay healthy and revert cleanly."""
    eps = ["-XX:+UnlockExperimentalVMOptions", "-XX:+UseEpsilonGC"]
    if not _gc_supported(eps):
        pytest.skip("Epsilon GC not available in this JVM")
    out, code = _run_agent_demo("experiments/allocation-tracker", "Demo",
                                extra_java=[*eps, "-Xmx1g"])
    assert code == 0, f"Epsilon run exited {code}:\n{out}"
    assert "PASS: allocation-tracker demo completed" in out, out
    assert "patches reverted" in out, f"VMDeath revert marker missing:\n{out}"
