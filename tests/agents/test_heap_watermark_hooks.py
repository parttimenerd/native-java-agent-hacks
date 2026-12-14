"""experiments/heap-watermark-hooks.

The agent library and the API jar are both built into <dir>/build/ — the agent
adds the jar to the boot class path from the directory holding the library, so
probe programs below only need the jar on the *javac* class path.
"""
import functools
import os
import re

import pytest

from conftest import REPO, agent, jdk_major_version, run

HW_DIR = "experiments/heap-watermark-hooks"
HW_EXP_DIR = f"{REPO}/{HW_DIR}"
HW_API_JAR = f"{HW_EXP_DIR}/build/heap-watermark-hooks-api.jar"
HW_CLASSES = f"{HW_EXP_DIR}/target/classes"


def hw_agent():
    return agent(HW_DIR)


def test_heap_watermark_hooks_build():
    """Agent library and API jar must build cleanly, side by side in build/."""
    out, code = run(["make", "-C", HW_EXP_DIR, "all"], timeout=300)
    assert code == 0, f"Build failed:\n{out}"
    assert os.path.exists(hw_agent()), f"agent library not found: {hw_agent()}"
    assert os.path.dirname(hw_agent()) == os.path.dirname(HW_API_JAR), \
        "API jar must sit next to the agent library (boot class path lookup)"
    assert os.path.exists(HW_API_JAR), f"api jar not found: {HW_API_JAR}"


# ── the bundled Demo (40 % / 55 % listener / 70 % fullGcFirst / cancel) ─────────


def _run_demo(gc_flag="-XX:+UseG1GC"):
    return run(["java", f"-agentpath:{hw_agent()}", gc_flag, "-Xmx128m",
                "-cp", HW_CLASSES, "me.bechberger.agent.Demo"], timeout=120)


@functools.lru_cache(maxsize=None)
def _g1_demo():
    """One G1 demo run shared by the marker tests below (~2 s each otherwise)."""
    return _run_demo()


def test_heap_watermark_hooks_passes():
    """Full demo must exit 0 and print DEMO-PASS."""
    out, code = _g1_demo()
    assert code == 0, f"Demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"


def test_heap_watermark_hooks_fires_40():
    """Runnable hook at 40% threshold must fire."""
    out, _ = _g1_demo()
    assert "HOOK-40-FIRED" in out, f"40% hook did not fire:\n{out}"


def test_heap_watermark_hooks_listener_gets_stats():
    """Listener hook at 55% must receive consistent usedBytes/capacityBytes/pct."""
    out, _ = _g1_demo()
    m = re.search(r"HOOK-55-FIRED used=(\d+)MB cap=(\d+)MB pct=([\d.,]+)%", out)
    assert m, f"55% listener did not fire with heap stats:\n{out}"
    used, cap = int(m.group(1)), int(m.group(2))
    pct = float(m.group(3).replace(",", "."))  # printf is locale-dependent
    assert 0 < used <= cap, f"implausible heap stats used={used} cap={cap}:\n{out}"
    assert pct >= 55.0, f"listener fired below its 55% threshold (pct={pct}):\n{out}"


def test_heap_watermark_hooks_fullgc_path():
    """Hook with doFullGcFirst() at 70% must fire after full GC confirmation."""
    out, _ = _g1_demo()
    assert "HOOK-70-FIRED" in out, f"70%+fullGcFirst hook did not fire:\n{out}"


def test_heap_watermark_hooks_cancel():
    """Cancelled hook must never be invoked."""
    out, _ = _g1_demo()
    assert "HOOK-DEREGISTER-OK" in out, \
        f"Cancelled hook was invoked or deregister check missing:\n{out}"


def test_heap_watermark_hooks_reverts_on_exit():
    """AGENTS.md rule 6: every doit_epilogue patch is reverted at VMDeath."""
    out, code = _g1_demo()
    assert code == 0, out
    assert "patches reverted" in out, f"missing revert summary at VMDeath:\n{out}"
    assert "hs_err" not in out, out


@pytest.mark.skipif(jdk_major_version() < 25,
                    reason="VM_SerialGCCollect vtable symbol only present in JDK 25+")
def test_heap_watermark_hooks_serial_gc():
    """Agent must work (hook fires) under SerialGC."""
    out, code = _run_demo("-XX:+UseSerialGC")
    assert code == 0,           f"Serial demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out,  f"Expected DEMO-PASS with SerialGC:\n{out}"
    assert "patched" in out,    f"Expected vtable patch log with SerialGC:\n{out}"


@pytest.mark.skipif(jdk_major_version() < 25,
                    reason="VM_ParallelGCCollect vtable symbol only present in JDK 25+")
def test_heap_watermark_hooks_parallel_gc():
    """Agent must work (hook fires) under ParallelGC."""
    out, code = _run_demo("-XX:+UseParallelGC")
    assert code == 0,           f"Parallel demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out,  f"Expected DEMO-PASS with ParallelGC:\n{out}"
    assert "patched" in out,    f"Expected vtable patch log with ParallelGC:\n{out}"


def test_heap_watermark_hooks_double_load_refused():
    """README: loading the agent twice fails VM startup deliberately — the
    second Agent_OnLoad finds every slot already patched."""
    lib = hw_agent()
    out, code = run(["java", f"-agentpath:{lib}", f"-agentpath:{lib}", "-version"],
                    timeout=60)
    assert code != 0, f"double load must fail startup:\n{out}"
    assert "no vtable patches succeeded" in out, out
    assert "hs_err" not in out, out


# ── probe programs compiled against the API jar ──────────────────────────────


def _compile_and_run(tmp_path, cls, src, xmx="128m", extra=()):
    path = tmp_path / f"{cls}.java"
    path.write_text(src)
    out, code = run(["javac", "-cp", HW_API_JAR, "-d", str(tmp_path), str(path)])
    assert code == 0, f"javac failed:\n{out}"
    return run(["java", f"-Xmx{xmx}", *extra, f"-agentpath:{hw_agent()}",
                "-cp", str(tmp_path), cls], timeout=120)


_HW_THRESHOLD_SRC = r"""
import me.bechberger.agent.HeapWatermark;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicInteger;

public class HwThreshold {
    public static void main(String[] args) throws Exception {
        ConcurrentLinkedQueue<Double> lowPcts = new ConcurrentLinkedQueue<>();
        AtomicInteger never = new AtomicInteger();
        AtomicInteger eager = new AtomicInteger();
        AtomicInteger lazy = new AtomicInteger();
        // fires on (almost) every GC; records the pct it was given
        HeapWatermark.onHeapAbove(0.01).cooldown(0).call((pct, u, c) -> lowPcts.add(pct));
        // 100 % of the committed heap after a GC is unreachable for a live JVM
        HeapWatermark.onHeapAbove(1.0).cooldown(0).run(never::incrementAndGet);
        // same threshold, different cooldowns
        HeapWatermark.onHeapAbove(0.01).cooldown(0).run(eager::incrementAndGet);
        HeapWatermark.onHeapAbove(0.01).cooldown(3600).run(lazy::incrementAndGet);

        byte[][] keep = new byte[4][];
        for (int i = 0; i < 6; i++) {
            keep[i % keep.length] = new byte[2 * 1024 * 1024];
            System.gc();
            Thread.sleep(150); // let the worker drain each snapshot
        }
        for (int i = 0; i < 50 && eager.get() < 2; i++) Thread.sleep(20);
        boolean pctOk = !lowPcts.isEmpty();
        for (double p : lowPcts) pctOk &= p >= 1.0 && p <= 100.0;
        System.out.println("HW-THRESHOLD low=" + lowPcts.size() + " never=" + never.get()
            + " eager=" + eager.get() + " lazy=" + lazy.get() + " pctOk=" + pctOk);
        keep = null;
    }
}
"""


def test_heap_watermark_thresholds_and_cooldown(tmp_path):
    """Thresholds and cooldowns are honoured: a 1 % hook fires with a pct >= its
    threshold, a 100 % hook never fires, and of two identical hooks the one
    with a 1 h cooldown fires exactly once while cooldown(0) fires repeatedly."""
    out, code = _compile_and_run(tmp_path, "HwThreshold", _HW_THRESHOLD_SRC)
    assert code == 0, f"exit {code}:\n{out}"
    m = re.search(r"HW-THRESHOLD low=(\d+) never=(\d+) eager=(\d+) lazy=(\d+) "
                  r"pctOk=(true|false)", out)
    assert m, f"probe did not report:\n{out}"
    low, never, eager, lazy = (int(m.group(i)) for i in range(1, 5))
    assert low >= 1 and m.group(5) == "true", f"low hook pct out of range:\n{out}"
    assert never == 0, f"100% hook fired:\n{out}"
    assert eager >= 2, f"cooldown(0) hook should fire on repeated GCs:\n{out}"
    assert lazy == 1, f"cooldown(3600) hook must fire exactly once:\n{out}"


_HW_THROW_SRC = r"""
import me.bechberger.agent.HeapWatermark;
import java.util.concurrent.atomic.AtomicBoolean;

public class DemoThrow {
    public static void main(String[] args) throws Exception {
        AtomicBoolean fired = new AtomicBoolean(false);
        HeapWatermark.onHeapAbove(0.05).cooldown(0).run(() -> {
            fired.set(true);
            throw new RuntimeException("boom from listener");
        });
        byte[][] junk = new byte[16][];
        for (int i = 0; i < junk.length && !fired.get(); i++) {
            junk[i] = new byte[1024 * 1024];
            System.gc();
            Thread.sleep(5);
        }
        if (!fired.get()) {
            System.out.println("HW-THROW-FAIL: hook never fired");
            System.exit(1);
        }
        System.out.println("HW-THROW-PASS");
    }
}
"""


def test_heap_watermark_throwing_listener_is_contained(tmp_path):
    """A listener that throws must not take the JVM down. Containment is
    two-layer: HeapWatermark.fire() catches Throwable in Java ("listener for
    hook #N threw"), and the native fire path additionally ExceptionClear()s
    anything still pending. Either layer must have logged."""
    out, code = _compile_and_run(tmp_path, "DemoThrow", _HW_THROW_SRC)
    java_side = "listener for hook" in out and "threw" in out
    native_side = "threw — exception cleared" in out
    assert java_side or native_side, f"throw was not contained/logged:\n{out}"
    assert "HW-THROW-PASS" in out, f"JVM must survive the throwing listener:\n{out}"
    assert code == 0, f"exit {code}:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"


_HW_ALLOC_SRC = r"""
import me.bechberger.agent.HeapWatermark;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

public class DemoAlloc {
    static final List<byte[]> SINK = new ArrayList<>();

    public static void main(String[] args) throws Exception {
        AtomicBoolean fired = new AtomicBoolean(false);
        HeapWatermark.onHeapAbove(0.01).cooldown(0).run(() -> {
            // 2M small objects: allocating on the VMThread would have crashed
            // the JVM outright before hooks moved to the worker thread.
            for (int i = 0; i < 2_000_000; i++) SINK.add(new byte[64]);
            fired.set(true);
        });
        byte[][] junk = new byte[4][];
        for (int i = 0; i < junk.length; i++) {
            junk[i] = new byte[1024 * 1024];
            System.gc();
            Thread.sleep(10);
        }
        // hook dispatch is asynchronous (worker thread): give it a window
        for (int i = 0; i < 300 && !fired.get() && SINK.size() < 2_000_000; i++) Thread.sleep(20);
        SINK.clear(); // release so shutdown GCs don't re-trigger the storm
        junk = null;
        if (!fired.get()) {
            System.out.println("HW-ALLOC-FAIL: allocating listener never completed");
            System.exit(1);
        }
        System.out.println("HW-ALLOC-PASS");
    }
}
"""


def test_heap_watermark_allocating_listener_survives(tmp_path):
    """Regression: the watermark callback previously ran on the VMThread inside
    doit_epilogue; a listener that allocated Java objects crashed the JVM
    (SIGILL, exit 132, no hs_err). Hooks now fire on a dedicated attached
    worker thread — this allocating listener must complete cleanly."""
    out, code = _compile_and_run(tmp_path, "DemoAlloc", _HW_ALLOC_SRC, xmx="512m")
    assert code == 0, f"JVM died or hung with allocating listener (exit {code}):\n{out}"
    assert "HW-ALLOC-PASS" in out, f"allocating listener did not complete:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"
