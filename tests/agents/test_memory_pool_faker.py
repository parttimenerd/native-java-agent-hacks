"""experiments/memory-pool-faker."""
import re

from conftest import _run_agent_demo

def test_memory_pool_faker_deflates_eden_stats():
    out, code = _run_agent_demo("experiments/memory-pool-faker", "Demo",
                          extra_java=["-XX:+UseG1GC"])
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "memory-pool-faker: G1EdenPool::get_memory_usage patched at slot 4" in out, \
        f"Missing patch log:\n{out}"
    m = re.search(r"(\d+) get_memory_usage calls intercepted; patch reverted", out)
    assert m and int(m.group(1)) >= 1, f"Missing intercept counter:\n{out}"
    assert "Demo done." in out, out


def test_memory_pool_faker_deflates_by_exactly_100x():
    out, code = _run_agent_demo(
        "experiments/memory-pool-faker", "Demo",
        extra_java=["-XX:+UseG1GC", "-Xmx256m"])
    assert code == 0, f"demo exited {code}:\n{out}"
    real = re.search(r"real: init=\d+ used=\d+ committed=(\d+)", out)
    assert real, f"No real-committed log line:\n{out}"
    row = re.search(r"^G1 Eden Space\s+\d+\s+(\d+)\s+(\d+)\s*$", out, re.M)
    assert row, f"No 'G1 Eden Space' JMX row:\n{out}"
    used_kb, committed_kb = int(row.group(1)), int(row.group(2))
    faked_committed = committed_kb * 1024
    real_committed = int(real.group(1))
    # faked value must be real/100 (allow one KiB of rounding wiggle)
    assert abs(faked_committed * 100 - real_committed) < 100 * 1024, \
        f"faked committed {faked_committed} != real/100 ({real_committed}):\n{out}"
    assert used_kb <= committed_kb, f"used {used_kb} > committed {committed_kb}:\n{out}"
