"""experiments/intrinsic-killer."""
import re

from conftest import REPO, run

def test_intrinsic_killer():
    out, code = run(["make", "-C", f"{REPO}/experiments/intrinsic-killer", "test"],
                    timeout=180)
    assert code == 0, f"intrinsic-killer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    # no-hardware-intrinsic indicator: patched sqrt must be far above 1 ns/op

    m = re.search(r"peak sqrt: ([\d,\.]+) ns/op", out)
    assert m, f"Expected sqrt timing line:\n{out}"
    nsperop = float(m.group(1).replace(",", "."))
    assert nsperop > 5.0, f"Expected sqrt > 5 ns/op with intrinsics vetoed, got {nsperop}:\n{out}"
    assert "bit-identical" in out, f"Expected bit-identical sqrt check:\n{out}"
