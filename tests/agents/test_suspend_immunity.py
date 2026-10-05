"""experiments/suspend-immunity."""
from conftest import REPO, run

def test_suspend_immunity():
    out, code = run(["make", "-C", f"{REPO}/experiments/suspend-immunity", "test"],
                    timeout=120)
    assert code == 0, f"suspend-immunity demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
