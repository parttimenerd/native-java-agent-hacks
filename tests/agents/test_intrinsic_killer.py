"""experiments/intrinsic-killer — C2Compiler::is_intrinsic_supported vtable patch.

The agent vetoes every C2 intrinsic. Behaviour that must hold:
  * the veto is live (denial counter > 0) and makes Math.sqrt measurably slow;
  * results of intrinsified methods are unchanged (only speed differs);
  * only C2 is affected (C1-only / -Xint runs see zero vetoes);
  * an unrelated class named `Demo` without the native is tolerated.
"""
import re
import subprocess

from conftest import REPO, agent, assert_no_crash, run

DIR = "experiments/intrinsic-killer"

# Exercises a spread of C2-intrinsified JDK methods and prints a checksum. Only
# EXACTLY specified operations are used: Math.sin/cos/tan/log/exp/pow are
# allowed to differ by 1 ulp between the C2 intrinsic stubs and the fallback
# Java code (x86_64 log/pow stubs really do), so they would make the
# "veto changes nothing" comparison flaky. Math.sqrt and Math.fma are exact. It
# a checksum. Run with -Xbatch -XX:-TieredCompilation so `kernel` is compiled
# by C2 synchronously before the measured call.
KERNEL = r"""
import java.util.Arrays;
import java.util.zip.CRC32;

public class Kernel {
    static long kernel(int seed) {
        long h = seed;
        byte[] a = new byte[257];
        for (int i = 0; i < a.length; i++) a[i] = (byte) (i * 31 + seed);
        byte[] b = new byte[a.length];
        System.arraycopy(a, 0, b, 0, a.length);
        h = h * 31 + (Arrays.equals(a, b) ? 1 : 0);
        CRC32 crc = new CRC32();
        crc.update(a, 0, a.length);
        h = h * 31 + crc.getValue();
        String s = "intrinsic-" + seed, t = "intrinsic-" + (seed + 1);
        h = h * 31 + s.compareTo(t) + s.indexOf('-') + (s.equals(t) ? 7 : 3) + s.hashCode();
        h = h * 31 + Double.doubleToRawLongBits(Math.sqrt(seed + 0.5));
        h = h * 31 + Double.doubleToRawLongBits(Math.fma(seed, 1.25, 0.5));
        h = h * 31 + Math.multiplyHigh(h, 0x9E3779B97F4A7C15L);
        h = h * 31 + Integer.bitCount(seed) + Long.numberOfTrailingZeros(h | 1L << 40);
        h = h * 31 + Math.abs(seed - 5000) + Math.min(seed, 77) + Math.max(seed, 3);
        return h;
    }

    public static void main(String[] args) {
        long sum = 0;
        for (int i = 0; i < 30_000; i++) sum += kernel(i);
        System.out.println("KERNEL-CHECKSUM=" + sum);
    }
}
"""


def _kernel_cp(tmp_path):
    src = tmp_path / "Kernel.java"
    src.write_text(KERNEL)
    subprocess.run(["javac", "-d", str(tmp_path), str(src)], check=True, timeout=60)
    return str(tmp_path)


def _denied(out):
    m = re.search(r"patch reverted on VMDeath \((\d+) intrinsics denied total\)", out)
    assert m, f"Missing VMDeath revert line:\n{out}"
    return int(m.group(1))


def test_demo_vetoes_sqrt_intrinsic():
    out, code = run(["make", "-C", f"{REPO}/{DIR}", "test"], timeout=180)
    assert code == 0, f"intrinsic-killer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    # Without the hardware intrinsic the patched sqrt must be far above 1 ns/op.
    m = re.search(r"peak sqrt: ([\d,\.]+) ns/op", out)
    assert m, f"Expected sqrt timing line:\n{out}"
    nsperop = float(m.group(1).replace(",", "."))
    assert nsperop > 5.0, f"Expected sqrt > 5 ns/op with intrinsics vetoed, got {nsperop}:\n{out}"
    assert "bit-identical (Math.sqrt vs StrictMath.sqrt): true" in out, out
    assert _denied(out) >= 1


def test_results_identical_with_and_without_veto(tmp_path):
    cp = _kernel_cp(tmp_path)
    flags = ["-Xbatch", "-XX:-TieredCompilation"]
    base, code = run(["java", *flags, "-cp", cp, "Kernel"], timeout=180)
    assert code == 0, base
    out, code = run(["java", *flags, f"-agentpath:{agent(DIR)}", "-cp", cp, "Kernel"],
                    timeout=180)
    assert_no_crash(out, code, "intrinsic-killer kernel")
    assert code == 0, out
    expected = re.search(r"KERNEL-CHECKSUM=(-?\d+)", base)
    got = re.search(r"KERNEL-CHECKSUM=(-?\d+)", out)
    assert expected and got, f"missing checksum:\n{base}\n---\n{out}"
    assert got.group(1) == expected.group(1), \
        f"veto changed results: {got.group(1)} != {expected.group(1)}"
    assert _denied(out) >= 1, f"C2 never consulted the patched slot:\n{out}"


def test_c1_only_and_interpreter_are_unaffected(tmp_path):
    cp = _kernel_cp(tmp_path)
    for flags in (["-XX:TieredStopAtLevel=1"], ["-Xint"]):
        out, code = run(["java", *flags, f"-agentpath:{agent(DIR)}", "-cp", cp, "Kernel"],
                        timeout=180)
        assert_no_crash(out, code, f"intrinsic-killer {flags}")
        assert code == 0 and "KERNEL-CHECKSUM=" in out, out
        assert _denied(out) == 0, f"{flags}: C2 hook fired without C2:\n{out}"


def test_foreign_demo_class_without_native_is_tolerated(tmp_path):
    """Any default-package class named Demo triggers RegisterNatives; when it
    lacks the native the agent must clear the exception and carry on."""
    src = tmp_path / "Demo.java"
    src.write_text("public class Demo { public static void main(String[] a) {"
                   " System.out.println(\"foreign Demo ran\"); } }")
    subprocess.run(["javac", "-d", str(tmp_path), str(src)], check=True, timeout=60)
    out, code = run(["java", f"-agentpath:{agent(DIR)}", "-cp", str(tmp_path), "Demo"],
                    timeout=60)
    assert_no_crash(out, code, "intrinsic-killer foreign Demo")
    assert code == 0 and "foreign Demo ran" in out, out
    assert "RegisterNatives on Demo failed" in out, out
