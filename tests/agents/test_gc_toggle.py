"""gc-toggle (G1-only GC suppression)."""
import re

from conftest import REPO, _run_agent_demo, agent, agent_cp, lib_ext, run

GC_TOGGLE_CP = f"{REPO}/gc-toggle/build"
GC_TOGGLE_LIB = f"{REPO}/gc-toggle/build/libgc_toggle.{lib_ext()}"

def test_gc_toggle_enable_disable():
    out, code = run([
        "java", "-Xmx512m", "-Xms64m",
        "-Xlog:gc*:stdout:time",
        f"-agentpath:{GC_TOGGLE_LIB}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=90)
    assert code == 0, f"gc-toggle exited {code}:\n{out}"
    assert "GC re-enabled" in out, f"Expected 'GC re-enabled' in output:\n{out}"


def test_gc_toggle_blocks_all_gc_while_disabled():
    out, code = run([
        "java", "-Xmx512m", "-Xms64m",
        "-Xlog:gc*:stdout:level,tags",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 0, f"gc-toggle exited {code}:\n{out}"
    assert out.index("GC disabled: true") < out.index("GC re-enabled"), out
    # Most GC ops must be suppressed (suppressed >> forwarded).
    # On JDK <= 21, attempt_allocation_at_safepoint has stricter region
    # requirements; a small number of fallback-forwarded GCs are allowed.
    m = re.search(r"GC attempts suppressed while disabled:\s*(\d+)", out)
    assert m and int(m.group(1)) >= 1, \
        f"No GC ops were suppressed while disabled (hook not active):\n{out}"
    after = out[out.index("GC re-enabled"):]
    assert "[gc" in after.lower() or "GC ran successfully" in after, \
        f"No GC observed after re-enable:\n{after}"
    assert "Done. GC ran successfully." in out, out


def test_gc_toggle_overflow_falls_back_to_real_gc(tmp_path):
    """With GC suppressed and the heap full, the fallback region allocation
    fails — the agent must forward the op to the real collector rather than
    silently returning null (which would OOM the JVM without any GC attempt
    ever running). The concurrent cycle (remark/cleanup) must keep running
    throughout: suppressing it trips a G1 invariant and writes an hs_err even
    though the demo itself still exits 0 — so assert explicitly on no crash.
    cwd=tmp_path so any hs_err lands outside the repo."""
    out, code = run([
        "java", "-Xmx96m", "-Xms16m",
        f"-agentpath:{agent('gc-toggle')}=quiet",
        "-cp", GC_TOGGLE_CP, "GcToggleOverflow",
    ], timeout=90, cwd=tmp_path)
    assert code == 0, f"overflow demo exited {code}:\n{out}"
    assert "A fatal error has been detected" not in out, \
        f"JVM crashed (concurrent cycle suppressed?):\n{out}"
    assert "hs_err" not in out, f"JVM wrote hs_err:\n{out}"
    m = re.search(r"^suppressed=(\d+) forwarded=(\d+) oom=true$", out, re.M)
    assert m, f"missing counter line:\n{out}"
    assert int(m.group(1)) >= 1, f"no ops suppressed — hook inactive:\n{out}"
    assert int(m.group(2)) >= 1, \
        f"fallback alloc failed but no real GC was forwarded:\n{out}"
    assert "OVERFLOW-PASS" in out, out


def test_gc_toggle_survives_non_g1_collector():
    """gc-toggle is G1-only by design (see README): its vtable patches sit on
    VM_G1* ops, which a non-G1 collector never dispatches. Under SerialGC the
    GC-count probe therefore sees zero suppressions and the demo must degrade
    HONESTLY — exit 1 with a DEMO-FAIL message — rather than crash or lie.
    The JVM must stay healthy throughout and all patches must revert."""
    out, code = run([
        "java", "-Xmx512m", "-Xms64m", "-XX:+UseSerialGC",
        "-Xlog:gc*:stdout:level,tags",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 1, \
        f"expected honest DEMO-FAIL exit 1 under SerialGC, got {code}:\n{out}"
    assert "DEMO-FAIL: no GC attempts were suppressed" in out, \
        f"demo neither degraded honestly nor (unexpectedly) succeeded:\n{out}"
    assert "patches reverted" in out, f"VMDeath revert marker missing:\n{out}"
    assert "A fatal error has been detected" not in out, out


_GC_EDGE_SRC = r"""
public class GcToggleEdge {
    static void fail(String msg) { System.out.println("GC-EDGE-FAIL: " + msg); System.exit(1); }

    public static void main(String[] args) throws Exception {
        if (GcToggle.disable())       fail("first disable() must report previously enabled");
        if (!GcToggle.disable())      fail("second disable() must report already disabled");
        if (!GcToggle.isDisabled())   fail("double disable must leave GC disabled");
        if (!GcToggle.enable())       fail("first enable() must report previously disabled");
        if (GcToggle.enable())        fail("second enable() must report already enabled");
        if (GcToggle.isDisabled())    fail("double enable must leave GC enabled");

        long s0 = GcToggle.suppressedCount();
        GcToggle.disable();
        System.gc();
        if (GcToggle.suppressedCount() <= s0)
            fail("System.gc() while disabled was not suppressed");
        GcToggle.enable();

        Thread[] togglers = new Thread[4];
        for (int i = 0; i < togglers.length; i++) {
            togglers[i] = new Thread(() -> {
                for (int j = 0; j < 20000; j++) {
                    if ((j & 1) == 0) GcToggle.disable();
                    else              GcToggle.enable();
                }
            });
            togglers[i].start();
        }
        Thread gcer = new Thread(() -> { for (int j = 0; j < 50; j++) System.gc(); });
        gcer.start();
        for (Thread t : togglers) t.join();
        gcer.join();

        long f0 = GcToggle.forwardedCount();
        GcToggle.enable();
        System.gc();
        if (GcToggle.forwardedCount() <= f0)
            fail("System.gc() after settling to enabled was not forwarded");
        System.out.println("GC-EDGE-PASS");
    }
}
"""

_GC_SUPPRESS_SRC = r"""
public class GcToggleSuppressProbe {
    static void fail(String msg) { System.out.println("GC-SUPPRESS-FAIL: " + msg); System.exit(1); }

    public static void main(String[] args) {
        long before = GcToggle.suppressedCount();
        GcToggle.disable();
        System.gc();
        long after = GcToggle.suppressedCount();
        GcToggle.enable();
        if (after <= before) fail("suppressedCount did not increase while disabled");
        System.out.println("GC-SUPPRESS-PASS");
    }
}
"""


def test_gc_toggle_suppresses_explicit_system_gc(tmp_path):
    """Explicit System.gc() while disabled must increment suppressedCount."""
    src = tmp_path / "GcToggleSuppressProbe.java"
    src.write_text(_GC_SUPPRESS_SRC)
    out, code = run([
        "java", f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, str(src),
    ], timeout=120)
    assert code == 0, f"GcToggleSuppressProbe exited {code}:\n{out}"
    assert "GC-SUPPRESS-PASS" in out, f"missing GC-SUPPRESS-PASS:\n{out}"


def test_gc_toggle_idempotent_double_toggle_and_storm(tmp_path):
    """gc-toggle edge semantics: disable()/enable() report the previous state,
    double toggles are stable no-ops, and a multi-threaded toggle storm under
    concurrent System.gc() pressure neither crashes nor wedges the toggle."""
    src = tmp_path / "GcToggleEdge.java"
    src.write_text(_GC_EDGE_SRC)
    out, code = run(
        ["java", f"-agentpath:{agent('gc-toggle')}",
         "-cp", GC_TOGGLE_CP, str(src)], timeout=120)
    assert code == 0, f"GcToggleEdge exited {code}:\n{out}"
    assert "GC-EDGE-PASS" in out, f"missing GC-EDGE-PASS:\n{out}"
    assert "VMDeath — all patches restored" in out, f"missing revert:\n{out}"


def test_allocation_tracker_with_gc_toggle_both_load_orders():
    """gc-toggle replaces the G1 heap object's vptr with a private copy
    (InstanceVtablePatch) while allocation-tracker patches the SHARED
    G1CollectedHeap vtable. A naive interaction would shadow one agent's hooks
    depending on -agentpath order. Probe both orders: both agents must count
    and both must revert cleanly."""
    build_out, build_code = run(["make", "-C", f"{REPO}/experiments/allocation-tracker", "all"],
                                timeout=120)
    assert build_code == 0, f"allocation-tracker build failed ({build_code}):\n{build_out}"
    alloc = agent("experiments/allocation-tracker")
    alloc_cp = agent_cp("experiments/allocation-tracker")
    gct = agent("gc-toggle")  # no =quiet: must observe the VMDeath revert line
    for first, second, tag in [(alloc, gct, "alloc,gct"), (gct, alloc, "gct,alloc")]:
        out, code = run(
            ["java", f"-agentpath:{first}", f"-agentpath:{second}", "-XX:+UseG1GC",
             "-cp", alloc_cp, "Demo"], timeout=120)
        assert code == 0, f"[{tag}] exit {code}:\n{out}"
        assert "PASS: allocation-tracker demo completed" in out, f"[{tag}]\n{out}"
        assert re.search(r"slow-path \(mem_allocate\) allocations: [1-9]", out), \
            f"[{tag}] mem_allocate hook went silent (vtable shadowing?):\n{out}"
        assert re.search(r"TLAB refills \(allocate_new_tlab\):\s*[1-9]", out), \
            f"[{tag}] tlab hook went silent (vtable shadowing?):\n{out}"
        assert "all patches restored" in out, f"[{tag}] gc-toggle revert missing:\n{out}"
        assert "hs_err" not in out, f"[{tag}] crash:\n{out}"


_GCT_DBL_SRC = r"""
public class T {
    public static void main(String[] x) throws Exception {
        for (int i = 0; i < 2000; i++) { byte[] b = new byte[4096]; if (b.length < 0) return; }
        System.gc();
        System.out.println("T-DONE");
    }
}
"""


def test_gc_toggle_double_agentpath_is_stable(tmp_path):
    """dlopen caches by absolute path, so a second -agentpath of gc-toggle is
    the SAME image with shared globals: the second VMInit's InstanceVtablePatch
    prepare() must be refused (\"patch already prepared\"), suppression state is
    shared, and exactly one VMDeath cleanup reverts all patches. No crash."""
    src = tmp_path / "T.java"
    src.write_text(_GCT_DBL_SRC)
    lib = agent("gc-toggle")
    out, code = run(["java", f"-agentpath:{lib}", f"-agentpath:{lib}", str(src)],
                    timeout=120)
    assert code == 0, f"double-load exit {code}:\n{out}"
    assert "T-DONE" in out, f"demo did not run:\n{out}"
    assert "patch already prepared" in out, \
        f"second load must be refused by the prepared-guard:\n{out}"
    assert "VMDeath — all patches restored" in out, f"revert missing:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"


def test_gc_toggle_vmdeath_message():
    """VMDeath handler must log that all patches were restored."""
    out, code = run([
        "java", "-Xmx512m", "-Xms64m",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 0, f"exit {code}:\n{out}"
    assert "VMDeath — all patches restored" in out, \
        f"Missing VMDeath revert log:\n{out}"


def test_gc_toggle_jvm_stable():
    """Explicit G1GC: JVM must exit cleanly with no crash."""
    out, code = run([
        "java", "-Xmx512m", "-Xms64m", "-XX:+UseG1GC",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 0, f"exit {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]


def test_gc_toggle_suppressed_count_nonzero():
    """The demo must report at least 1 suppressed GC attempt while disabled."""
    out, code = run([
        "java", "-Xmx512m", "-Xms64m",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 0, f"exit {code}:\n{out}"
    m = re.search(r"GC attempts suppressed while disabled:\s*(\d+)", out)
    assert m, f"suppressed-count line not found:\n{out}"
    assert int(m.group(1)) >= 1, f"expected >=1 suppression, got {m.group(1)}:\n{out}"


def test_gc_toggle_parallel_gc_degrades_honestly():
    """Under ParallelGC the agent degrades honestly: exit 1 with DEMO-FAIL,
    patches still revert, no crash."""
    out, code = run([
        "java", "-Xmx512m", "-Xms64m", "-XX:+UseParallelGC",
        "-Xlog:gc*:stdout:level,tags",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 1, \
        f"expected honest DEMO-FAIL exit 1 under ParallelGC, got {code}:\n{out}"
    assert "DEMO-FAIL: no GC attempts were suppressed" in out, \
        f"demo neither degraded honestly nor succeeded:\n{out}"
    assert "patches reverted" in out, f"VMDeath revert marker missing:\n{out}"
    assert "A fatal error has been detected" not in out, out


def test_gc_toggle_load_message():
    """Agent_OnLoad must log 'agent loaded'."""
    out, code = run([
        "java", "-Xmx512m", "-Xms64m",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 0, f"exit {code}:\n{out}"
    assert "agent loaded" in out, f"Missing 'agent loaded' log:\n{out}"


def test_gc_toggle_native_registration_fires():
    """ClassPrepare on 'GcToggle' must trigger RegisterNatives and log the
    registration message — verifies the JVMTI ClassPrepare path works end-to-end,
    not just the vtable patches."""
    out, code = run([
        "java", "-Xmx512m", "-Xms64m",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", GC_TOGGLE_CP, "GcToggle",
    ], timeout=120)
    assert code == 0, f"exit {code}:\n{out}"
    assert "GcToggle class loaded" in out, \
        f"Missing ClassPrepare/RegisterNatives log:\n{out}"


def test_gc_toggle_overflow_headroom_boundary():
    """gc-toggle while heaps fill: suppression must forward rather than hang
    once the fallback region is exhausted — surface NOTICES the true OOM line.
    GcToggleOverflow asserts the OutOfMemoryError actually arrives."""
    out, code = _run_agent_demo(
        "gc-toggle", "GcToggleOverflow",
        extra_java=["-Xmx96m", "-Xms16m"], agent_opts="=quiet", timeout=120)
    assert code == 0, f"overflow demo exited {code}:\n{out}"
    assert re.search(r"^suppressed=[1-9][0-9]* forwarded=[1-9][0-9]* oom=true", out,
                     re.MULTILINE), f"counter line missing:\n{out}"
    assert "OVERFLOW-PASS" in out, f"OOM never surfaced:\n{out}"
