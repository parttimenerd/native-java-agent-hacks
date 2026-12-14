"""experiments/method-call-counter — _i2i_entry / _from_interpreted_entry
counting-forwarder stubs (aarch64 + LSE, Linux x86_64)."""
import os

import pytest

from conftest import REPO, agent, agent_cp, assert_no_crash, run, write_sleeper

_D = "experiments/method-call-counter"
_DEMO_OPTS = "method=Demo.work1,method=Demo.work2"


def _run_demo(opts=_DEMO_OPTS, extra_java=None):
    cmd = ["java", *(extra_java or []), f"-agentpath:{agent(_D)}={opts}",
           "-cp", agent_cp(_D), "Demo"]
    return run(cmd, timeout=120)


def test_method_call_counter():
    out, code = run(["make", "-C", f"{REPO}/experiments/method-call-counter", "test"],
                    timeout=120)
    assert code == 0, f"method-call-counter demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    # exact counts: 3 interpreted calls survive the C1 threshold thanks to
    # not-compilable marking; work2's 5000 calls include c2i-adapter dispatches
    assert "METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" in out, \
        f"Expected exact per-method counts:\n{out}"
    # entry points are restored before VMDeath returns
    assert "reverted 2 Method* patch(es)" in out, f"Missing VMDeath revert:\n{out}"


def test_method_call_counter_interpreted_mode():
    """method-call-counter swaps _from_interpreted_entry / _i2i_entry. Under
    -Xint every call flows through the interpreted path only — counts must be
    exact (no compiled-code bypass)."""
    out, code = _run_demo(extra_java=["-Xint"])
    assert code == 0, f"exit {code} (-Xint):\n{out}"
    assert "DEMO-PASS" in out, f"counts wrong under -Xint:\n{out}"

_MCC_RACE_SRC = r"""
import java.net.URL;
import java.net.URLClassLoader;

// Round-9 regression: two target classes loaded concurrently by independent
// class loaders — ClassPrepare fires on two threads at once. The agent must
// serialize its slot-table/patch path so neither patch is lost or double-
// counted. Both methods are then called exactly once; the summary must show
// exactly one call each and total=2.
public class MccRace {
    public static void main(String[] args) throws Exception {
        final URL u = new java.io.File(args[0]).toURI().toURL();
        final Class<?>[] classes = new Class<?>[2];
        Thread[] ts = new Thread[2];
        for (int i = 0; i < 2; i++) {
            final int idx = i;
            ts[i] = new Thread(() -> {
                try {
                    URLClassLoader cl = new URLClassLoader(new URL[]{u}, null);
                    classes[idx] = Class.forName(idx == 0 ? "WOne" : "WTwo", false, cl);
                    classes[idx].getDeclaredMethod("m");
                } catch (Throwable t) { throw new RuntimeException(t); }
            });
        }
        for (Thread t : ts) t.start();
        for (Thread t : ts) t.join();
        for (int i = 0; i < 2; i++) {
            Object r = classes[i].getDeclaredMethod("m").invoke(null);
            if (!Integer.valueOf(i + 1).equals(r)) throw new IllegalStateException("bad m()");
        }
        String s = Demo.callSummary();
        System.out.println("summary: " + s);
        if (Demo.totalCalls() != 2 || !s.contains("WOne.m=1") || !s.contains("WTwo.m=1")) {
            throw new IllegalStateException("counts wrong: " + s);
        }
        System.out.println("MCC-RACE-PASS");
    }
}
"""


def test_method_call_counter_concurrent_class_loaders(tmp_path):
    """ClassPrepare can fire concurrently on different loader threads; the
    agent's patch path must be serialized (round-9 fix) so two racing patches
    claim distinct slots and both methods are counted exactly."""
    lib = agent(_D)
    if not os.path.exists(lib):
        pytest.skip("method-call-counter agent not built")
    (tmp_path / "WOne.java").write_text(
        "public class WOne { public static int m() { return 1; } }")
    (tmp_path / "WTwo.java").write_text(
        "public class WTwo { public static int m() { return 2; } }")
    (tmp_path / "MccRace.java").write_text(_MCC_RACE_SRC)
    for src in ("WOne.java", "WTwo.java", "MccRace.java"):
        out, code = run(["javac", "-cp", agent_cp(_D),
                         "-d", str(tmp_path), str(tmp_path / src)], timeout=60)
        assert code == 0, f"javac {src} failed:\n{out}"
    out, code = run(
        ["java", f"-agentpath:{lib}=method=WOne.m,method=WTwo.m",
         "-cp", f"{agent_cp(_D)}{os.pathsep}{tmp_path}", "MccRace",
         str(tmp_path)], timeout=90)
    assert code == 0, f"exit {code}:\n{out}"
    assert "MCC-RACE-PASS" in out, f"concurrent-loader counts wrong:\n{out}"
    assert "reverted 2 Method* patch(es)" in out, f"revert count wrong:\n{out}"


# ── option parser robustness: method= targets are operator-controlled ────────
# Malformed specs are reported and skipped (agent stays inert); the 17th target
# past the fixed 16-slot cap is refused. None of these may crash the JVM.

MCC_MALFORMED = ["method=NoDot", "method=.m", "method=C.", "method="]


@pytest.mark.parametrize("opts", MCC_MALFORMED,
                         ids=["no-dot", "empty-class", "empty-method", "empty-value"])
def test_malformed_method_target_rejected_without_crash(opts):
    out, code = run(["java",
                     f"-agentpath:{agent('experiments/method-call-counter')}={opts}",
                     "-version"], timeout=60)
    assert code == 0, f"rc={code} for '{opts}':\n{out}"
    assert "A fatal error has been detected" not in out, out
    assert "malformed target" in out, f"missing malformed-target report:\n{out}"


def test_target_cap_refuses_17th():
    """Only kMaxTargets (16) method= specs may be active; the 17th must be
    refused with an explicit log line, not silently dropped or overflowing."""
    opts = ",".join(f"method=C.m{i}" for i in range(17))
    out, code = run(["java",
                     f"-agentpath:{agent('experiments/method-call-counter')}={opts}",
                     "-version"], timeout=60)
    assert code == 0, f"rc={code}:\n{out}"
    assert "target cap (16) reached" in out, f"missing cap report:\n{out}"
    assert "16 target(s)" in out, f"expected 16 active targets:\n{out}"


# ── behaviour beyond the demo ────────────────────────────────────────────────


def test_vmdeath_summary_keeps_per_method_counts():
    """Regression: the VMDeath log line used to be built after the slots were
    deactivated and lost every per-method entry ('METHOD-COUNTER total=5003')."""
    out, code = _run_demo()
    assert code == 0, out
    assert "method-call-counter: METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" in out, \
        f"VMDeath summary lost per-method counts:\n{out}"


def test_counts_exact_under_xcomp():
    """-Xcomp compiles every caller on first call; the not-compilable +
    dont_inline marking must keep the targets counted through c2i adapters."""
    out, code = _run_demo(extra_java=["-Xcomp"])
    assert_no_crash(out, code, "method-call-counter -Xcomp")
    assert code == 0, out
    assert "summary: METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" in out, out


def test_flags_offset_derived_from_vmstructs():
    """Method::_flags is not in gHotSpotVMStructs; the agent derives it from
    its neighbours and must succeed on the supported JDKs (no fallback)."""
    out, code = _run_demo()
    assert code == 0, out
    assert "Method::_flags at +-1" not in out and "unexpected Method layout" not in out, out
    assert "Method::_flags at +" in out, out


def test_native_and_missing_methods_rejected(tmp_path):
    """Native targets have no generic _i2i_entry and must be refused; a
    method name that does not exist is reported. The JVM keeps running."""
    write_sleeper(tmp_path, settle_s=0)
    out, code = run(["java",
                     f"-agentpath:{agent(_D)}=method=java.lang.Object.hashCode,"
                     "method=Sleeper.nosuch",
                     str(tmp_path / "Sleeper.java")], cwd=str(tmp_path), timeout=60)
    assert_no_crash(out, code, "native/missing targets")
    assert code == 0, out
    assert "java/lang/Object.hashCode is native — cannot patch" in out, out
    assert "no patchable method Sleeper.nosuch in LSleeper;" in out, out
    assert "reverted" not in out, f"nothing should have been patched:\n{out}"


def test_no_targets_stays_inert():
    out, code = run(["java", f"-agentpath:{agent(_D)}", "-version"], timeout=60)
    assert code == 0, out
    assert "nothing to do; staying inert" in out, out


def test_unknown_option_reported():
    out, code = run(["java", f"-agentpath:{agent(_D)}=frobnicate,quiet", "-version"],
                    timeout=60)
    assert_no_crash(out, code, "unknown option")
    assert "unknown option 'frobnicate'" in out, out
    assert "unknown option 'quiet'" not in out, "log keywords must not be reported"
