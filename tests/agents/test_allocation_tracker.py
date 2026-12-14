"""allocation-tracker (G1 allocation hooks)."""
import re

import pytest

from conftest import _run_agent_demo, _gc_supported, agent, assert_no_crash, run, write_sleeper

_D = "experiments/allocation-tracker"


def _stats(out):
    """Parse the VMDeath statistics block into a dict of ints."""
    slow = re.search(r"slow-path \(mem_allocate\) allocations: (\d+), (\d+) bytes", out)
    tlab = re.search(r"TLAB refills \(allocate_new_tlab\): +(\d+), (\d+) bytes requested", out)
    total = re.search(r"total allocations: (\d+)", out)
    total_b = re.search(r"total bytes tracked: (\d+)", out)
    assert slow and tlab and total and total_b, f"statistics block incomplete:\n{out}"
    return {"slow_n": int(slow.group(1)), "slow_b": int(slow.group(2)),
            "tlab_n": int(tlab.group(1)), "tlab_b": int(tlab.group(2)),
            "total_n": int(total.group(1)), "total_b": int(total_b.group(1))}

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


def test_allocation_tracker_counts_humongous_bytes_and_totals():
    """The demo allocates 4 x 4 MiB humongous arrays, which must all go through
    mem_allocate: at least 16 MiB on the slow path.  Totals are the sums.
    -Xmx256m pins the G1 region size to 1 MiB so the arrays are humongous on
    any host (on very large heaps regions grow to 32 MiB)."""
    out, code = _run_agent_demo(_D, "Demo", extra_java=["-Xmx256m"])
    assert code == 0, f"demo exited {code}:\n{out}"
    st = _stats(out)
    assert st["slow_n"] >= 4, f"expected >=4 humongous slow-path allocations: {st}"
    assert st["slow_b"] >= 16 * 1024 * 1024, f"humongous bytes missing: {st}"
    assert st["tlab_b"] > 0, st
    assert st["total_n"] == st["slow_n"] + st["tlab_n"], st
    assert st["total_b"] == st["slow_b"] + st["tlab_b"], st
    assert "allocation-tracker: 2 patches reverted" in out, out


def test_allocation_tracker_counts_stay_zero_without_g1():
    """Under SerialGC the patched G1CollectedHeap vtable is never dispatched
    through, so every counter must stay exactly zero (no stray attribution)."""
    out, code = _run_agent_demo(_D, "Demo", extra_java=["-Xmx128m", "-XX:+UseSerialGC"])
    assert code == 0, f"SerialGC run exited {code}:\n{out}"
    st = _stats(out)
    assert st["total_n"] == 0 and st["total_b"] == 0, f"non-G1 run counted: {st}"


def test_allocation_tracker_double_load_refused_cleanly(tmp_path):
    """README: a second -agentpath finds its own replacements in the slots, so
    the verified slot scan fails and VM startup is refused — no crash."""
    write_sleeper(tmp_path, settle_s=0)
    lib = agent(_D)
    out, code = run(["java", f"-agentpath:{lib}", f"-agentpath:{lib}",
                     str(tmp_path / "Sleeper.java")], cwd=str(tmp_path), timeout=60)
    assert_no_crash(out, code, "allocation-tracker double load")
    assert code == 1, f"double load should fail VM init:\n{out}"
    assert "failed to patch G1CollectedHeap::mem_allocate()" in out, out
