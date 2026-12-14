"""experiments/memory-pool-faker — G1EdenPool::get_memory_usage vtable patch.

The agent divides the G1 Eden pool's used/committed by 100. Only that pool
may change; the heap itself and every other pool must stay as they are.
"""
import re
import subprocess

from conftest import _run_agent_demo, agent, assert_no_crash, run

DIR = "experiments/memory-pool-faker"

# Prints every memory pool's usage at startup (before any GC: deterministic
# committed sizes for a fixed -Xms/-Xmx).
POOLS = """
import java.lang.management.*;
public class Pools {
    public static void main(String[] a) {
        for (MemoryPoolMXBean p : ManagementFactory.getMemoryPoolMXBeans()) {
            MemoryUsage u = p.getUsage();
            if (u == null) continue;
            System.out.println("POOL[" + p.getName() + "] used=" + u.getUsed()
                               + " committed=" + u.getCommitted());
        }
    }
}
"""
HEAP = ["-Xms256m", "-Xmx256m"]


def _pools_cp(tmp_path):
    src = tmp_path / "Pools.java"
    src.write_text(POOLS)
    subprocess.run(["javac", "-d", str(tmp_path), str(src)], check=True, timeout=60)
    return str(tmp_path)


def _pools(out):
    return {name: (int(used), int(committed)) for name, used, committed in
            re.findall(r"^POOL\[(.+?)\] used=(\d+) committed=(\d+)$", out, re.M)}


def _intercepted(out):
    m = re.search(r"(\d+) get_memory_usage calls intercepted; patch reverted", out)
    assert m, f"Missing VMDeath summary:\n{out}"
    return int(m.group(1))


def test_demo_deflates_eden_stats():
    out, code = _run_agent_demo(DIR, "Demo", extra_java=["-XX:+UseG1GC"])
    assert_no_crash(out, code, "memory-pool-faker demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(r"memory-pool-faker: G1EdenPool::get_memory_usage patched at slot \d+", out), \
        f"Missing patch log:\n{out}"
    assert _intercepted(out) >= 1, out
    assert "Demo done." in out, out


def test_logged_real_vs_faked_is_exactly_100x():
    out, code = _run_agent_demo(DIR, "Demo", extra_java=["-XX:+UseG1GC", "-Xmx256m"])
    assert code == 0, f"demo exited {code}:\n{out}"
    reals = re.findall(r"#(\d+) real: init=\d+ used=(\d+) committed=(\d+)", out)
    fakes = dict((n, (int(u), int(c))) for n, u, c in
                 re.findall(r"#(\d+) faked: used=(\d+) committed=(\d+)", out))
    assert reals, f"No real/faked log lines:\n{out}"
    for n, used, committed in reals:
        assert fakes.get(n) == (int(used) // 100, int(committed) // 100), \
            f"call #{n}: real used={used} committed={committed} faked={fakes.get(n)}"
    row = re.search(r"^G1 Eden Space\s+\d+\s+(\d+)\s+(\d+)\s*$", out, re.M)
    assert row, f"No 'G1 Eden Space' JMX row:\n{out}"
    assert int(row.group(1)) <= int(row.group(2)), f"used > committed:\n{out}"


def test_only_eden_pool_changes_compared_to_baseline(tmp_path):
    cp = _pools_cp(tmp_path)
    base_out, code = run(["java", "-XX:+UseG1GC", *HEAP, "-cp", cp, "Pools"], timeout=60)
    assert code == 0, base_out
    out, code = run(["java", "-XX:+UseG1GC", *HEAP, f"-agentpath:{agent(DIR)}=quiet",
                     "-cp", cp, "Pools"], timeout=60)
    assert_no_crash(out, code, "memory-pool-faker pools")
    assert code == 0, out
    base, faked = _pools(base_out), _pools(out)
    assert "G1 Eden Space" in base and base.keys() == faked.keys(), f"{base}\n{faked}"

    eden_committed = base["G1 Eden Space"][1]
    assert eden_committed > 0, base_out
    assert faked["G1 Eden Space"][1] == eden_committed // 100, \
        f"Eden committed {faked['G1 Eden Space'][1]} != {eden_committed} / 100"
    # Committed sizes of the other heap pools are fixed at startup: unchanged.
    for pool in ("G1 Old Gen", "G1 Survivor Space"):
        if pool in base:
            assert faked[pool][1] == base[pool][1], f"{pool} changed: {base[pool]} -> {faked[pool]}"


def test_non_g1_collector_is_untouched(tmp_path):
    """SerialGC has no G1EdenPool: the patch is installed but never called."""
    cp = _pools_cp(tmp_path)
    base_out, code = run(["java", "-XX:+UseSerialGC", *HEAP, "-cp", cp, "Pools"], timeout=60)
    assert code == 0, base_out
    out, code = run(["java", "-XX:+UseSerialGC", *HEAP, f"-agentpath:{agent(DIR)}",
                     "-cp", cp, "Pools"], timeout=60)
    assert_no_crash(out, code, "memory-pool-faker serial")
    assert code == 0, out
    assert _intercepted(out) == 0, out
    assert _pools(out)["Eden Space"][1] == _pools(base_out)["Eden Space"][1], \
        f"Serial Eden must not be deflated:\n{base_out}\n---\n{out}"


def test_quiet_option_silences_logs_but_still_fakes(tmp_path):
    cp = _pools_cp(tmp_path)
    out, code = run(["java", "-XX:+UseG1GC", *HEAP, f"-agentpath:{agent(DIR)}=quiet",
                     "-cp", cp, "Pools"], timeout=60)
    assert code == 0, out
    assert "[hotpatch]" not in out, f"quiet should silence agent logs:\n{out}"
    assert "G1 Eden Space" in _pools(out), out
