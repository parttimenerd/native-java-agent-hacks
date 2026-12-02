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
    # Find all logged real committed values and all faked committed values.
    # The JMX table may read during any call; use the matching pair from the
    # same invocation to verify the 100x deflation ratio.
    pairs = re.findall(
        r"real: init=\d+ used=\d+ committed=(\d+).*?\n.*?faked: used=\d+ committed=(\d+)",
        out)
    assert pairs, f"No real/faked committed pair in log:\n{out}"
    # At least one pair must demonstrate the 100x deflation (allow rounding to 1 KiB).
    ok = any(abs(int(f) * 100 - int(r)) < 1024 for r, f in pairs)
    assert ok, (
        f"No real/faked pair shows 100x deflation:\n"
        + "\n".join(f"  real={r} faked={f} ratio={int(r)/(int(f) or 1):.1f}x" for r, f in pairs)
        + f"\nfull output:\n{out}"
    )
    row = re.search(r"^G1 Eden Space\s+\d+\s+(\d+)\s+(\d+)\s*$", out, re.M)
    assert row, f"No 'G1 Eden Space' JMX row:\n{out}"
    used_kb, committed_kb = int(row.group(1)), int(row.group(2))
    assert used_kb <= committed_kb, f"used {used_kb} > committed {committed_kb}:\n{out}"
