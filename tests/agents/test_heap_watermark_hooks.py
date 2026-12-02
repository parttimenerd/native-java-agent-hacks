"""heap-watermark-hooks."""
import os

import pytest

from conftest import REPO, agent, jdk_major_version, lib_ext, run

HW_EXP_DIR = f"{REPO}/experiments/heap-watermark-hooks"
HW_AGENT = f"{HW_EXP_DIR}/libheap_watermark_hooks.{lib_ext()}"
HW_API_JAR = f"{HW_EXP_DIR}/heap-watermark-hooks-api.jar"
HW_CLASSES = f"{HW_EXP_DIR}/target/classes"


def test_heap_watermark_hooks_build():
    """Agent dylib and API jar must build cleanly."""
    out, code = run(["make", "-C", HW_EXP_DIR, "all"])
    assert code == 0, f"Build failed:\n{out}"
    assert os.path.exists(HW_AGENT),   f"dylib not found: {HW_AGENT}"
    assert os.path.exists(HW_API_JAR), f"api jar not found: {HW_API_JAR}"


def _run_demo():
    return run([
        "java",
        f"-agentpath:{HW_AGENT}",
        "-XX:+UseG1GC", "-Xmx128m",
        "-cp", f"{HW_CLASSES}:{HW_API_JAR}",
        "me.bechberger.agent.Demo",
    ], timeout=120)


def test_heap_watermark_hooks_passes():
    """Full demo must exit 0 and print DEMO-PASS."""
    out, code = _run_demo()
    assert code == 0,          f"Demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"


def test_heap_watermark_hooks_fires_40():
    """Runnable hook at 40% threshold must fire."""
    out, _ = _run_demo()
    assert "HOOK-40-FIRED" in out, f"40% hook did not fire:\n{out}"


def test_heap_watermark_hooks_listener_gets_stats():
    """Listener hook at 55% must receive usedBytes and capacityBytes."""
    out, _ = _run_demo()
    assert "HOOK-55-FIRED" in out, f"55% listener did not fire:\n{out}"
    # Output format: HOOK-55-FIRED used=NMB cap=NMB pct=N.N%
    assert "used=" in out and "cap=" in out and "pct=" in out, \
        f"55% listener did not include heap stats:\n{out}"


def test_heap_watermark_hooks_fullgc_path():
    """Hook with doFullGcFirst() at 70% must fire after full GC confirmation."""
    out, _ = _run_demo()
    assert "HOOK-70-FIRED" in out, f"70%+fullGcFirst hook did not fire:\n{out}"


def test_heap_watermark_hooks_cancel():
    """Cancelled hook must never be invoked."""
    out, _ = _run_demo()
    assert "HOOK-DEREGISTER-OK" in out, \
        f"Cancelled hook was invoked or deregister check missing:\n{out}"


def _run_demo_gc(gc_flag):
    return run([
        "java",
        f"-agentpath:{HW_AGENT}",
        gc_flag, "-Xmx128m",
        "-cp", f"{HW_CLASSES}:{HW_API_JAR}",
        "me.bechberger.agent.Demo",
    ], timeout=120)


@pytest.mark.skipif(jdk_major_version() < 25,
                    reason="VM_SerialGCCollect vtable symbol only present in JDK 25+")
def test_heap_watermark_hooks_serial_gc():
    """Agent must work (hook fires) under SerialGC."""
    out, code = _run_demo_gc("-XX:+UseSerialGC")
    assert code == 0,           f"Serial demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out,  f"Expected DEMO-PASS with SerialGC:\n{out}"
    assert "patched" in out,    f"Expected vtable patch log with SerialGC:\n{out}"


@pytest.mark.skipif(jdk_major_version() < 25,
                    reason="VM_ParallelGCCollect vtable symbol only present in JDK 25+")
def test_heap_watermark_hooks_parallel_gc():
    """Agent must work (hook fires) under ParallelGC."""
    out, code = _run_demo_gc("-XX:+UseParallelGC")
    assert code == 0,           f"Parallel demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out,  f"Expected DEMO-PASS with ParallelGC:\n{out}"
    assert "patched" in out,    f"Expected vtable patch log with ParallelGC:\n{out}"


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
    """A listener that throws must not take the JVM down: the fire path runs
    inside a VM_G1CollectForAllocation::doit_epilogue hook, so a propagating
    exception would be fatal mid-epilogue. The agent must ExceptionClear and
    continue."""
    src = tmp_path / "DemoThrow.java"
    src.write_text(_HW_THROW_SRC)
    api_jar = f"{REPO}/experiments/heap-watermark-hooks/heap-watermark-hooks-api.jar"
    out, code = run(["javac", "-cp", api_jar, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(
        ["java", "-Xmx128m", f"-agentpath:{agent('experiments/heap-watermark-hooks')}",
         "-cp", str(tmp_path), "DemoThrow"], timeout=120)
    # Containment is two-layer: HeapWatermark.fire() catches Throwable in Java
    # ("listener for hook #N threw"), and the native fire path additionally
    # ExceptionClear()s anything still pending. Either layer must have logged.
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
            // the JVM outright before the round-6 worker-thread redesign.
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
    """Round-6 regression: the watermark callback previously ran on the VMThread
    inside doit_epilogue; a listener that allocated Java objects crashed the JVM
    (SIGILL, exit 132, no hs_err). Since the fix, hooks fire on a dedicated
    attached worker thread — this allocating listener must complete cleanly."""
    src = tmp_path / "DemoAlloc.java"
    src.write_text(_HW_ALLOC_SRC)
    api_jar = f"{REPO}/experiments/heap-watermark-hooks/heap-watermark-hooks-api.jar"
    out, code = run(["javac", "-cp", api_jar, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(
        ["java", "-Xmx512m", f"-agentpath:{agent('experiments/heap-watermark-hooks')}",
         "-cp", str(tmp_path), "DemoAlloc"], timeout=120)
    assert code == 0, f"JVM died or hung with allocating listener (exit {code}):\n{out}"
    assert "HW-ALLOC-PASS" in out, f"allocating listener did not complete:\n{out}"
    assert "hs_err" not in out, f"crash:\n{out}"
