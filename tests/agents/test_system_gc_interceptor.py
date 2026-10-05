"""experiments/system-gc-interceptor."""
from conftest import REPO, run

def test_system_gc_interceptor():
    out, code = run(["make", "-C", f"{REPO}/experiments/system-gc-interceptor", "test"],
                    timeout=120)
    assert code == 0, f"system-gc-interceptor demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "SYSTEM-GC-INTERCEPTOR systemCalls=1 runtimeCalls=1" in out, \
        f"Expected interception counter output:\n{out}"
