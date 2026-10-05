"""experiments/structured-jvm-log-bridge."""
import re

from conftest import REPO, run

def test_structured_jvm_log_bridge():
    out, code = run(["make", "-C", f"{REPO}/experiments/structured-jvm-log-bridge", "test"],
                    timeout=120)
    assert code == 0, f"structured-jvm-log-bridge demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "STRUCTURED-JVM-LOG-BRIDGE" in out, f"Expected bridge summary output:\n{out}"
    assert "dropped=0" in out, f"Expected no dropped bridged records:\n{out}"


def test_structured_jvm_log_bridge_counters():
    out, code = run(["make", "-C", f"{REPO}/experiments/structured-jvm-log-bridge", "test"],
                    timeout=180)
    assert code == 0, f"demo failed:\n{out}"
    m = re.search(r"seen=([1-9]\d*) emitted=([1-9]\d*) dropped=(\d+)", out)
    assert m, f"Missing counter line:\n{out}"
    seen, emitted, dropped = int(m.group(1)), int(m.group(2)), int(m.group(3))
    assert emitted <= seen, f"emitted {emitted} > seen {seen}:\n{out}"
    assert dropped == 0, f"dropped {dropped} != 0:\n{out}"
