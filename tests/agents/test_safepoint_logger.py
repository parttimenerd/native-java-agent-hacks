"""safepoint-logger."""
import re

import pytest

from conftest import REPO, agent, lib_ext, run

def test_safepoint_logger_logs_ops():
    out, code = run([
        "java", "-Xmx128m", "-Xms32m",
        f"-agentpath:{REPO}/safepoint-logger/libsafepoint_logger.{lib_ext()}",
        "-cp", f"{REPO}/safepoint-logger", "SafepointLoggerDemo",
    ], timeout=90)
    assert code == 0, f"safepoint-logger exited {code}:\n{out}"
    assert "[safepoint]" in out, f"Expected [safepoint] log lines:\n{out}"
    # The vtable hook must produce NAMED op lines (e.g. G1CollectFull), not
    # only the unnamed JVMTI GC fallback — guards the concrete-vtable patch.
    assert re.search(r"\[safepoint\] (?!GC\b)\S+ \d+\.\d+ms", out), \
        f"only unnamed GC fallback lines — vtable hook inert?:\n{out}"
    assert "SafepointLoggerDemo done" in out, f"Expected demo to complete:\n{out}"


def test_safepoint_logger_line_format_and_revert():
    out, code = run([
        "java", "-Xmx128m", "-Xms32m",
        f"-agentpath:{agent('safepoint-logger')}",
        "-cp", f"{REPO}/safepoint-logger", "SafepointLoggerDemo",
    ], timeout=90)
    assert code == 0, f"safepoint-logger exited {code}:\n{out}"
    lines = re.findall(r"^\[safepoint\] \S+ \d+\.\d+ms thread=.*$", out, re.M)
    assert len(lines) >= 3, \
        f"Expected >= 3 well-formed [safepoint] lines, got {len(lines)}:\n{out}"


_GC_STORM_SRC = r"""
public class GcStorm {
    public static void main(String[] a) throws Exception {
        Thread[] t = new Thread[6];
        for (int i = 0; i < t.length; i++) {
            t[i] = new Thread(() -> {
                for (int j = 0; j < 100; j++) {
                    System.gc();
                    Thread.yield();
                }
            });
            t[i].start();
        }
        for (Thread w : t) w.join();
        System.out.println("STORM-DONE");
    }
}
"""


def test_safepoint_logger_gc_storm_no_drop_no_crash(tmp_path):
    """600 forced System.gc() calls from 6 threads — a safepoint storm through
    the agent's VM-operation begin/end hooks (async-signal-safe reads only).
    The thread-name lookup in each hook runs from inside the VM thread; nothing
    may corrupt the JVM, and the run must complete."""
    src = tmp_path / "GcStorm.java"
    src.write_text(_GC_STORM_SRC)
    lib = agent("safepoint-logger")
    out, code = run(["java", f"-agentpath:{lib}", str(src)], timeout=120)
    assert code == 0, f"safepoint storm exit {code}:\n{out[-3000:]}"
    assert "STORM-DONE" in out, f"storm did not finish:\n{out[-3000:]}"
    # The vtable hook (concrete subclass patch) must name the op — a run with
    # only "[safepoint] GC" lines means the hook went inert and only the JVMTI
    # fallback survived (the exact regression this test guards).
    named = re.findall(r"^\[safepoint\] (?!GC\b)\S+ \d+\.\d+ms", out, re.M)
    assert len(named) >= 100, \
        f"expected >=100 named VM-op lines (e.g. G1CollectFull), got {len(named)}:\n{out[-3000:]}"
    assert "patches reverted" in out, f"VMDeath revert missing:\n{out[-3000:]}"

    # The dashboard must aggregate the named op lines into per-name buckets.
    assert "[safepoint-summary] per-op wall-clock pauses" in out, \
        f"summary header missing:\n{out[-3000:]}"
    buckets = re.findall(
        r"^\[safepoint-summary\] (\S+)\s+count=(\d+) total=([\d.]+)ms max=([\d.]+)ms$",
        out, re.M)
    assert buckets, f"no [safepoint-summary] bucket lines:\n{out[-3000:]}"
    # Sum of bucket counts must cover the named per-event lines (the vtable
    # hook feeds both), and every bucket's max must be >= its mean.
    total_count = sum(int(c) for _, c, _, _ in buckets)
    assert total_count >= len(named), \
        f"bucket count sum {total_count} < named lines {len(named)}:\n{buckets}"
    for name, c, total, mx in buckets:
        c, total, mx = int(c), float(total), float(mx)
        assert c >= 1 and mx > 0 and total >= mx - 1e-6, \
            f"implausible bucket {name}: count={c} total={total} max={mx}"


_ALLOC_STORM_SRC = r"""
public class AllocStorm {
    public static void main(String[] a) throws Exception {
        java.util.List<byte[]> keep = new java.util.ArrayList<>();
        for (int i = 0; i < 100000; i++) {
            keep.add(new byte[256]);
            if (keep.size() > 20000) keep.clear();
            if (i % 20000 == 0) System.gc();
        }
        System.out.println("STORM-DONE");
    }
}
"""


@pytest.mark.parametrize("gc_flags,want_ops", [
    # JDK <= 21 uses VM_GenCollect* names; JDK 22+ renamed to VM_SerialGCCollect
    (["-XX:+UseSerialGC"], ["SerialGCCollect", "GenCollect"]),
    # JDK <= 21 uses VM_ParallelGCSystemGC; JDK 22+ renamed to VM_ParallelGCCollect
    (["-XX:+UseParallelGC"], ["ParallelGCCollect", "ParallelGCSystemGC", "GenParallel"]),
    (["-XX:+UseG1GC"], ["G1CollectFull"]),
])
def test_safepoint_logger_collector_matrix_names_ops(gc_flags, want_ops, tmp_path):
    """Every collector must produce NAMED safepoint lines — System.gc()
    dispatches collector-specific op classes (SerialGCCollect, ParallelGCCollect,
    G1CollectFull), so a G1-only hook table silently reports nothing under
    SerialGC/ParallelGC (round-5 probe caught exactly that)."""
    src = tmp_path / "AllocStorm.java"
    src.write_text(_ALLOC_STORM_SRC)
    lib = agent("safepoint-logger")
    out, code = run(["java", *gc_flags, "-Xms16m", "-Xmx256m",
                     f"-agentpath:{lib}", str(src)], timeout=120)
    assert code == 0, f"exit {code}:\n{out[-2000:]}"
    named = re.findall(r"^\[safepoint\] (?!GC\b)\S+", out, re.M)
    assert any(any(w in n for w in want_ops) for n in named), \
        f"expected a named op line containing one of {want_ops}, got {named[:8]}:\n{out[-2000:]}"
    assert "A fatal error has been detected" not in out, out[-2000:]
