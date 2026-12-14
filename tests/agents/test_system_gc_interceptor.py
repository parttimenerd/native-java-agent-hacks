"""experiments/system-gc-interceptor — Method* entry surgery on System.gc / Runtime.gc.

The agent swaps the interpreter entries of both methods for counter stubs that
return immediately, so (under -Xint) no explicit GC ever runs.
"""
import re
import subprocess

from conftest import REPO, agent, assert_no_crash, run

DIR = "experiments/system-gc-interceptor"

# N threads, each calling System.gc() (even ids) or Runtime.gc() (odd ids)
# PER times. Exercises the atomic counter stubs from many threads at once.
GC_STORM = """
public class GcStorm {
    public static void main(String[] a) throws Exception {
        int threads = Integer.parseInt(a[0]), per = Integer.parseInt(a[1]);
        Thread[] ts = new Thread[threads];
        for (int t = 0; t < threads; t++) {
            final boolean runtime = (t & 1) == 1;
            ts[t] = new Thread(() -> {
                for (int i = 0; i < per; i++) {
                    if (runtime) Runtime.getRuntime().gc(); else System.gc();
                }
            });
            ts[t].start();
        }
        for (Thread t : ts) t.join();
        System.out.println("GcStorm done");
    }
}
"""


def _compile_storm(tmp_path):
    src = tmp_path / "GcStorm.java"
    src.write_text(GC_STORM)
    subprocess.run(["javac", "-d", str(tmp_path), str(src)], check=True, timeout=60)
    return str(tmp_path)


def _storm(tmp_path, threads, per, agent_opts="", with_agent=True, extra=()):
    cp = _compile_storm(tmp_path)
    cmd = ["java", "-Xint", *extra]
    if with_agent:
        cmd.append(f"-agentpath:{agent(DIR)}{agent_opts}")
    cmd += ["-cp", cp, "GcStorm", str(threads), str(per)]
    return run(cmd, timeout=120)


def _death_counts(out):
    m = re.search(r"reverted patches on VMDeath \(system=(\d+) runtime=(\d+)\)", out)
    assert m, f"Missing VMDeath revert line:\n{out}"
    return int(m.group(1)), int(m.group(2))


def test_demo_intercepts_each_call_once():
    out, code = run(["make", "-C", f"{REPO}/{DIR}", "test"], timeout=120)
    assert code == 0, f"system-gc-interceptor demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "SYSTEM-GC-INTERCEPTOR systemCalls=1 runtimeCalls=1" in out, out
    assert "patched java/lang/System.gc and java/lang/Runtime.gc" in out, out
    assert _death_counts(out) == (1, 1)


def test_no_explicit_gc_reaches_the_heap(tmp_path):
    """-Xlog:gc names explicit collections 'System.gc()'. Control run first:
    without the agent they appear; with it there must be none."""
    out, code = _storm(tmp_path, 1, 3, with_agent=False, extra=["-Xlog:gc"])
    assert code == 0, out
    assert "System.gc()" in out, f"control run: expected explicit GCs in -Xlog:gc:\n{out}"

    out, code = _storm(tmp_path, 2, 3, extra=["-Xlog:gc"])
    assert_no_crash(out, code, "system-gc-interceptor storm")
    assert code == 0 and "GcStorm done" in out, out
    assert "System.gc()" not in out, f"an explicit GC slipped past the agent:\n{out}"
    assert _death_counts(out) == (3, 3)


def test_counters_exact_under_thread_storm(tmp_path):
    """8 threads x 2000 calls: the stubs' atomic RMW must not lose increments
    (a plain load/add/store lost ~60% of them before the ldxr/stxr fix)."""
    out, code = _storm(tmp_path, 8, 2000)
    assert_no_crash(out, code, "system-gc-interceptor storm")
    assert code == 0 and "GcStorm done" in out, out
    assert _death_counts(out) == (4 * 2000, 4 * 2000)


def test_quiet_option_silences_info_but_still_intercepts(tmp_path):
    out, code = _storm(tmp_path, 1, 5, agent_opts="=quiet", extra=["-Xlog:gc"])
    assert code == 0 and "GcStorm done" in out, out
    assert "[hotpatch]" not in out, f"quiet should suppress agent info logs:\n{out}"
    assert "System.gc()" not in out, f"quiet must not disable interception:\n{out}"


def test_unknown_option_is_ignored(tmp_path):
    out, code = _storm(tmp_path, 1, 2, agent_opts="=no-such-option")
    assert code == 0 and "GcStorm done" in out, out
    assert _death_counts(out) == (2, 0)
