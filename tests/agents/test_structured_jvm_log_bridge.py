"""experiments/structured-jvm-log-bridge — InstanceVtablePatch on tty's defaultStream::write.

The hook copies every tty write into a ring buffer (then forwards to the
original); a drain thread delivers the records to Demo.recordLog via JNI.
"""
import re
import subprocess

from conftest import REPO, agent, assert_no_crash, run

DIR = "experiments/structured-jvm-log-bridge"

# Prints its own PrintCompilation-visible hot method, no Demo class involved.
HOT = """
public class Hot {
    static long spin(long n) { long s = 0; for (long i = 0; i < n; i++) s += i ^ (s >>> 3); return s; }
    public static void main(String[] a) {
        long s = 0;
        for (int i = 0; i < 2000; i++) s += spin(5000);
        System.out.println("Hot done " + s);
    }
}
"""


def _summary(out):
    m = re.search(r"reverted on VMDeath \(seen=(\d+) emitted=(\d+) dropped=(\d+) "
                  r"structured=(\d+) unstructured=(\d+)\)", out)
    assert m, f"Missing VMDeath summary:\n{out}"
    seen, emitted, dropped, structured, unstructured = map(int, m.groups())
    return dict(seen=seen, emitted=emitted, dropped=dropped,
                structured=structured, unstructured=unstructured)


def _compile(tmp_path, name, src):
    path = tmp_path / f"{name}.java"
    path.write_text(src)
    subprocess.run(["javac", "-d", str(tmp_path), str(path)], check=True, timeout=60)
    return str(tmp_path)


def test_demo_bridges_records_to_java():
    out, code = run(["make", "-C", f"{REPO}/{DIR}", "test"], timeout=180)
    assert code == 0, f"structured-jvm-log-bridge demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    m = re.search(r"STRUCTURED-JVM-LOG-BRIDGE seen=(\d+) emitted=(\d+) dropped=(\d+) "
                  r"structured=(\d+) unstructured=(\d+) records=(\d+)", out)
    assert m, f"Missing counter line:\n{out}"
    seen, emitted, dropped, structured, unstructured, records = map(int, m.groups())
    assert 0 < emitted <= seen, f"emitted {emitted} vs seen {seen}:\n{out}"
    assert dropped == 0, f"dropped {dropped} != 0:\n{out}"
    # The demo snapshots its record list before reading the counter, and the
    # drain keeps running in between, so records may lag emitted (by at most
    # one in-flight record the other way).
    assert 0 < records <= emitted + 1, f"Java saw {records} records, agent emitted {emitted}:\n{out}"
    assert re.search(r"installed on _tty slot=\d+", out), out
    final = _summary(out)
    assert final["emitted"] >= emitted and final["dropped"] == 0, out
    # Every write is classified exactly once (checked on the final, quiescent counters).
    assert final["structured"] + final["unstructured"] == final["seen"], out


def test_observation_only_tty_output_unchanged(tmp_path):
    """PrintCompilation goes through tty: with the hook installed the lines
    must still reach stdout intact (the original write always runs)."""
    cp = _compile(tmp_path, "Hot", HOT)
    r = subprocess.run(["java", f"-agentpath:{agent(DIR)}", "-XX:+PrintCompilation",
                        "-cp", cp, "Hot"], capture_output=True, text=True, timeout=120)
    out = r.stdout + r.stderr
    assert_no_crash(out, r.returncode, "structured-jvm-log-bridge PrintCompilation")
    assert r.returncode == 0 and "Hot done" in r.stdout, out
    assert re.search(r"^\s*\d+\s+\d+\s+.*Hot::spin \(\d+ bytes\)", r.stdout, re.M), \
        f"PrintCompilation line for Hot::spin missing from stdout:\n{r.stdout}"
    s = _summary(r.stderr)
    assert s["seen"] > 0, f"hook saw no tty writes:\n{out}"
    # No Demo class -> nothing can be delivered to Java.
    assert s["emitted"] == 0, out


def test_foreign_demo_class_is_tolerated(tmp_path):
    """A default-package Demo without the natives or recordLog must not break
    class initialisation or crash the drain thread."""
    cp = _compile(tmp_path, "Demo", "public class Demo { public static void main(String[] a) {"
                                    " System.out.println(\"foreign Demo ran\"); } }")
    out, code = run(["java", f"-agentpath:{agent(DIR)}", "-XX:+PrintCompilation",
                     "-cp", cp, "Demo"], timeout=60)
    assert_no_crash(out, code, "structured-jvm-log-bridge foreign Demo")
    assert code == 0 and "foreign Demo ran" in out, out
    assert "RegisterNatives on Demo failed" in out, out
    assert "Demo.recordLog not found" in out, out
    assert _summary(out)["emitted"] == 0


def test_quiet_option(tmp_path):
    cp = _compile(tmp_path, "Hot", HOT)
    out, code = run(["java", f"-agentpath:{agent(DIR)}=quiet", "-cp", cp, "Hot"], timeout=120)
    assert code == 0 and "Hot done" in out, out
    assert "[hotpatch]" not in out, f"quiet should silence agent info logs:\n{out}"
