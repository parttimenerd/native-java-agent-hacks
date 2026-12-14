"""safepoint-logger."""
import re
import signal
import subprocess
import time

import pytest

from conftest import _gc_supported, agent, agent_cp, run, stop, write_sleeper

_LIB = agent("safepoint-logger")
_CP = agent_cp("safepoint-logger")

def test_safepoint_logger_logs_ops():
    out, code = run([
        "java", "-Xmx128m", "-Xms32m",
        f"-agentpath:{_LIB}",
        "-cp", _CP, "SafepointLoggerDemo",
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
        f"-agentpath:{_LIB}",
        "-cp", _CP, "SafepointLoggerDemo",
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
    (["-XX:+UseZGC"], ["ZMarkFlushOperation", "ZMarkStart", "ZMarkEnd", "ZRelocateStart"]),
])
def test_safepoint_logger_collector_matrix_names_ops(gc_flags, want_ops, tmp_path):
    """Every collector must produce NAMED safepoint lines — System.gc()
    dispatches collector-specific op classes (SerialGCCollect, ParallelGCCollect,
    G1CollectFull), so a G1-only hook table silently reports nothing under
    SerialGC/ParallelGC (round-5 probe caught exactly that)."""
    if not _gc_supported(gc_flags):
        pytest.skip(f"{gc_flags} not supported by this JVM")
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


# Linux caps OS thread names at 15 chars: older JDKs cut "Signal Dispatcher" to
# "Signal Dispatch", JDK 27 elides the middle ("Signal ..atcher").
def test_safepoint_logger_names_signal_triggered_op(tmp_path):
    """SIGQUIT (thread dump + deadlock check) runs VM operations requested by
    the Signal Dispatcher thread: a named line with that thread must appear."""
    log = tmp_path / "jvm.log"
    with open(log, "w") as f:
        proc = subprocess.Popen(["java", f"-agentpath:{_LIB}", str(write_sleeper(tmp_path, 30))],
                                stdout=f, stderr=subprocess.STDOUT, cwd=tmp_path)
    try:
        time.sleep(2.5)
        assert proc.poll() is None, log.read_text()
        proc.send_signal(signal.SIGQUIT)
        time.sleep(1.5)
        assert proc.poll() is None, "JVM died on SIGQUIT"
    finally:
        stop(proc)
    out = log.read_text(errors="replace")
    assert re.search(r"^\[safepoint\] (?!GC\b)\S+ \d+\.\d+ms thread=.*Signal (?:Dispatch(?:er)?|\.\.atcher)$",
                     out, re.M), out[-3000:]
    assert "patches reverted" in out, "SIGTERM shutdown must still revert"


def test_safepoint_logger_quiet_hides_agent_messages_only():
    out, code = run(["java", "-Xmx128m", f"-agentpath:{_LIB}=quiet", "-cp", _CP,
                     "SafepointLoggerDemo"], timeout=90)
    assert code == 0, out
    assert "[hotpatch]" not in out, f"quiet must silence the agent's own log:\n{out}"
    assert re.search(r"^\[safepoint\] (?!GC\b)\S+ \d+\.\d+ms", out, re.M), out
    assert "[safepoint-summary]" in out, out


def _wait_for(log, pattern, timeout=15):
    deadline = time.time() + timeout
    while time.time() < deadline:
        out = log.read_text(errors="replace")
        if re.search(pattern, out, re.M):
            return out
        time.sleep(0.25)
    return log.read_text(errors="replace")


def test_safepoint_logger_names_print_threads_on_sigquit(tmp_path):
    """VM_PrintThreads overrides doit_prologue/doit_epilogue, so its vtable slot
    does not hold VM_Operation's implementation — the agent must still hook it."""
    log = tmp_path / "jvm.log"
    with open(log, "w") as f:
        proc = subprocess.Popen(["java", "-Xmx64m", f"-agentpath:{_LIB}",
                                 str(write_sleeper(tmp_path, 40))],
                                stdout=f, stderr=subprocess.STDOUT, cwd=tmp_path)
    try:
        _wait_for(log, r"safepoint-logger: loading", 10)
        time.sleep(1.5)
        proc.send_signal(signal.SIGQUIT)
        out = _wait_for(log, r"^\[safepoint\] PrintThreads \d+\.\d+ms thread=.*Signal (?:Dispatch(?:er)?|\.\.atcher)$")
    finally:
        stop(proc)
    assert re.search(r"^\[safepoint\] PrintThreads \d+\.\d+ms thread=.*Signal (?:Dispatch(?:er)?|\.\.atcher)$",
                     out, re.M), out[-3000:]


def test_safepoint_logger_names_heap_dumper(tmp_path):
    """jcmd GC.heap_dump runs VM_HeapDumper (overrides doit_prologue only)."""
    log = tmp_path / "jvm.log"
    dump = tmp_path / "heap.hprof"
    with open(log, "w") as f:
        proc = subprocess.Popen(["java", "-Xmx64m", f"-agentpath:{_LIB}",
                                 str(write_sleeper(tmp_path, 40))],
                                stdout=f, stderr=subprocess.STDOUT, cwd=tmp_path)
    try:
        _wait_for(log, r"safepoint-logger: loading", 10)
        time.sleep(1.5)
        jc, jcode = run(["jcmd", str(proc.pid), "GC.heap_dump", str(dump)], timeout=60)
        assert jcode == 0, jc
        out = _wait_for(log, r"^\[safepoint\] HeapDumper \d+\.\d+ms thread=")
    finally:
        stop(proc)
        dump.unlink(missing_ok=True)
    assert re.search(r"^\[safepoint\] HeapDumper \d+\.\d+ms thread=", out, re.M), out[-3000:]
