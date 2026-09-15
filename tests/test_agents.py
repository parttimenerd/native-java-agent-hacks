"""
tests/test_agents.py — pytest harness for native-java-agent-hacks.

Requires: all agents built (`make build`), pytest installed.
Run: pytest tests/test_agents.py -v
"""
import subprocess
import os
import glob
import pytest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def run(args, **kwargs):
    kwargs.setdefault("capture_output", True)
    kwargs.setdefault("text", True)
    kwargs.setdefault("timeout", 60)
    r = subprocess.run(args, **kwargs)
    return r.stdout + r.stderr, r.returncode


def agent(name):
    return f"{REPO}/{name}/lib{name.replace('-', '_')}.dylib"


# ── Build smoke tests ──────────────────────────────────────────────────────────

AGENTS = [
    "gc-toggle",
    "thread-hider",
    "thread-namer",
    "math-random-override",
    "tty-hijack",
    "npe-stub",
    "gc-disabler",
    "hotpatch",
    "clock-skew",
    "safepoint-logger",
    "jit-suppressor",
    "experiments/suspend-immunity",
    "experiments/intrinsic-killer",
    "experiments/thread-dump-annotator",
    "experiments/system-gc-guard",
]


@pytest.mark.parametrize("agent_name", AGENTS)
def test_agent_builds(agent_name):
    out, code = run(["make", "-C", f"{REPO}/{agent_name}", "all"])
    assert code == 0, f"{agent_name} build failed:\n{out}"


# ── Slot descriptor verification ──────────────────────────────────────────────

def test_slot_descriptors_verified():
    """All canonical VtableSlot descriptors must pass against live libjvm."""
    import re
    dylib = f"{REPO}/hotpatch/libhotpatch_test.dylib"
    out, code = run([
        "java", f"-agentpath:{dylib}", "-version",
    ])
    assert re.search(r"All \d+ slot descriptors OK", out), \
        f"Expected 'All N slot descriptors OK' in output:\n{out}"
    assert "FAIL" not in out, f"Slot descriptor failures:\n{out}"
    # Each slot should be reported as OK
    for desc in ["JavaThread::is_hidden", "JavaThread::name",
                 "ThreadDumpDCmd::execute",
                 "G1CollectedHeap::collect", "G1CollectedHeap::do_full",
                 "VM_G1CollectForAllocation::doit", "VM_G1CollectFull::doit",
                 "defaultStream::write",
                 "VM_Operation::doit_prologue", "VM_Operation::doit_epilogue",
                 "C2Compiler::is_intrinsic_supported",
                 "SuspendThreadHandshake::do_thread",
                 "SystemGCDCmd::execute"]:
        assert desc in out, f"Expected '{desc}' in slot descriptor output:\n{out}"


# ── experiments/suspend-immunity ───────────────────────────────────────────────

def test_suspend_immunity():
    out, code = run(["make", "-C", f"{REPO}/experiments/suspend-immunity", "test"],
                    timeout=120)
    assert code == 0, f"suspend-immunity demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "dropped SuspendThreadHandshake" in out, \
        f"Expected handshake-drop evidence:\n{out}"


# ── experiments/intrinsic-killer ───────────────────────────────────────────────

def test_intrinsic_killer():
    out, code = run(["make", "-C", f"{REPO}/experiments/intrinsic-killer", "test"],
                    timeout=180)
    assert code == 0, f"intrinsic-killer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    # no-hardware-intrinsic indicator: patched sqrt must be far above 1 ns/op
    import re
    m = re.search(r"peak sqrt: ([\d,\.]+) ns/op", out)
    assert m, f"Expected sqrt timing line:\n{out}"
    nsperop = float(m.group(1).replace(",", "."))
    assert nsperop > 5.0, f"Expected sqrt > 5 ns/op with intrinsics vetoed, got {nsperop}:\n{out}"
    assert "bit-identical" in out, f"Expected bit-identical sqrt check:\n{out}"


# ── experiments/thread-dump-annotator ──────────────────────────────────────────

def test_thread_dump_annotator():
    out, code = run(["make", "-C", f"{REPO}/experiments/thread-dump-annotator", "test"],
                    timeout=120)
    assert code == 0, f"thread-dump-annotator demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "thread dump requested seq=1 source=AttachAPI" in out, \
        f"Expected AttachAPI audit line:\n{out}"
    assert "ctx=checkout-service" in out, \
        f"Expected ctx option in audit line:\n{out}"
    assert "stock thread entries present: true" in out, \
        f"Expected stock dump intact:\n{out}"


# ── experiments/system-gc-guard ────────────────────────────────────────────────

def test_system_gc_guard():
    out, code = run(["make", "-C", f"{REPO}/experiments/system-gc-guard", "test"],
                    timeout=120)
    assert code == 0, f"system-gc-guard demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "blocked explicit GC seq=1 source=AttachAPI" in out, \
        f"Expected blocked-GC audit line:\n{out}"
    assert "zero collections ran" in out, \
        f"Expected no-GC observation:\n{out}"


# ── thread-hider ──────────────────────────────────────────────────────────────

def test_thread_hider_hides_main():
    out, code = run([
        "java", f"-agentpath:{REPO}/thread-hider/libthread_hider.dylib",
        "-cp", f"{REPO}/thread-hider", "ThreadHider",
    ])
    assert code == 0, f"thread-hider exited {code}:\n{out}"
    # Demo prints "main thread in getAllStackTraces: false" when hidden
    assert "getAllStackTraces: false" in out, \
        f"Expected main thread hidden from getAllStackTraces:\n{out}"


# ── thread-namer ──────────────────────────────────────────────────────────────

def test_thread_namer_produces_names():
    out, code = run([
        "java", f"-agentpath:{REPO}/thread-namer/libthread_namer.dylib",
        "-cp", f"{REPO}/thread-namer", "ThreadNamer",
    ])
    assert code == 0, f"thread-namer exited {code}:\n{out}"
    # Agent patches C++ vtable (Layer 1) and Java Thread.name field (Layer 2)
    assert "patched" in out, \
        f"Expected '[hotpatch] patched' lines in output:\n{out}"
    # Thread.getName() must return random adjective-noun names (Layer 2 visible in demo output)
    import re
    assert re.search(r'\w+-\w+', out), \
        f"Expected adjective-noun names in Thread.getName() output:\n{out}"


# ── math-random-override ──────────────────────────────────────────────────────

def test_math_random_deterministic():
    out, code = run([
        "java", f"-agentpath:{REPO}/math-random-override/libmath_random_override.dylib",
        "-cp", f"{REPO}/math-random-override", "MathRandomOverride",
    ])
    assert code == 0, f"math-random-override exited {code}:\n{out}"
    # Default step 0.001: output contains 0.001, 0.002, etc.
    assert "0.001" in out, f"Expected deterministic sequence starting at 0.001:\n{out}"


# ── tty-hijack ────────────────────────────────────────────────────────────────

def test_tty_hijack_writes_gz():
    # Use -version to exit quickly so VMDeath fires and flushes the gz file
    run([
        "java",
        f"-agentpath:{REPO}/tty-hijack/libtty_hijack.dylib=quiet",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-version",
    ])
    gz_files = glob.glob(f"{REPO}/tty_hijack_*.log.gz") or glob.glob(f"{REPO}/tty-hijack/tty_hijack_*.log.gz")
    assert gz_files, "Expected at least one tty_hijack_*.log.gz file"
    assert os.path.getsize(gz_files[-1]) > 0, "gz file is empty"


# ── npe-stub ──────────────────────────────────────────────────────────────────

def test_npe_mode0_builds():
    """npe-stub mode 0 builds; runtime behavior is JVM-version-specific."""
    assert os.path.exists(f"{REPO}/npe-stub/libnpe_hijack_mode0.dylib"), \
        "libnpe_hijack_mode0.dylib not found — run make -C npe-stub all"


def test_npe_mode1_builds():
    """npe-stub mode 1 builds; runtime behavior is JVM-version-specific."""
    assert os.path.exists(f"{REPO}/npe-stub/libnpe_hijack_mode1.dylib"), \
        "libnpe_hijack_mode1.dylib not found — run make -C npe-stub all"


# ── gc-toggle ─────────────────────────────────────────────────────────────────

def test_gc_toggle_enable_disable():
    out, code = run([
        "java", "-Xmx512m", "-Xms64m",
        "-Xlog:gc*:stdout:time",
        f"-agentpath:{REPO}/gc-toggle/libgc_toggle.dylib",
        "-cp", f"{REPO}/gc-toggle", "GcToggle",
    ], timeout=90)
    assert code == 0, f"gc-toggle exited {code}:\n{out}"
    assert "GC re-enabled" in out, f"Expected 'GC re-enabled' in output:\n{out}"


# ── gc-disabler ───────────────────────────────────────────────────────────────

def test_gc_disabler_builds():
    """gc-disabler requires a large heap for its smoke test; just verify it builds."""
    out, code = run(["make", "-C", f"{REPO}/gc-disabler", "all"])
    assert code == 0, f"gc-disabler build failed:\n{out}"
    assert os.path.exists(f"{REPO}/gc-disabler/libgc_disabler.dylib"), \
        "libgc_disabler.dylib not found after build"


# ── clock-skew ────────────────────────────────────────────────────────────────

def test_clock_skew_demo_runs():
    out, code = run([
        "java", f"-agentpath:{REPO}/clock-skew/libclock_skew.dylib=10.0",
        "-cp", f"{REPO}/clock-skew", "ClockSkewDemo",
    ])
    assert code == 0, f"clock-skew exited {code}:\n{out}"
    assert "ClockSkewDemo done" in out, f"Expected demo to complete:\n{out}"
    assert "sample" in out, f"Expected sample lines:\n{out}"


# ── safepoint-logger ──────────────────────────────────────────────────────────

def test_safepoint_logger_logs_ops():
    out, code = run([
        "java", "-Xmx128m", "-Xms32m",
        f"-agentpath:{REPO}/safepoint-logger/libsafepoint_logger.dylib",
        "-cp", f"{REPO}/safepoint-logger", "SafepointLoggerDemo",
    ], timeout=90)
    assert code == 0, f"safepoint-logger exited {code}:\n{out}"
    assert "[safepoint]" in out, f"Expected [safepoint] log lines:\n{out}"
    assert "SafepointLoggerDemo done" in out, f"Expected demo to complete:\n{out}"


# ── jit-suppressor ────────────────────────────────────────────────────────────

def test_jit_suppressor_api():
    out, code = run([
        "java", "-XX:+PrintCompilation",
        f"-agentpath:{REPO}/jit-suppressor/libjit_suppressor.dylib",
        "-cp", f"{REPO}/jit-suppressor", "JitSuppressorDemo",
    ], timeout=90)
    assert code == 0, f"jit-suppressor exited {code}:\n{out}"
    assert "suppressed: true" in out, f"Expected 'suppressed: true':\n{out}"
    assert "re-allowed: true" in out, f"Expected 're-allowed: true':\n{out}"
    assert "JitSuppressorDemo done" in out, f"Expected demo to complete:\n{out}"


# ── heap-watermark-hooks ──────────────────────────────────────────────────────

EXP_DIR = f"{REPO}/heap-watermark-hooks"
AGENT   = f"{EXP_DIR}/libheap_watermark_hooks.dylib"
API_JAR = f"{EXP_DIR}/heap-watermark-hooks-api.jar"
CLASSES = f"{EXP_DIR}/target/classes"


def test_heap_watermark_hooks_build():
    """Agent dylib and API jar must build cleanly."""
    out, code = run(["make", "-C", EXP_DIR, "all"])
    assert code == 0, f"Build failed:\n{out}"
    assert os.path.exists(AGENT),   f"dylib not found: {AGENT}"
    assert os.path.exists(API_JAR), f"api jar not found: {API_JAR}"


def _run_demo():
    return run([
        "java",
        f"-agentpath:{AGENT}",
        "-XX:+UseG1GC", "-Xmx128m",
        "-cp", f"{CLASSES}:{API_JAR}",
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
        f"-agentpath:{AGENT}",
        gc_flag, "-Xmx128m",
        "-cp", f"{CLASSES}:{API_JAR}",
        "me.bechberger.agent.Demo",
    ], timeout=120)


def test_heap_watermark_hooks_serial_gc():
    """Agent must work (hook fires) under SerialGC."""
    out, code = _run_demo_gc("-XX:+UseSerialGC")
    assert code == 0,           f"Serial demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out,  f"Expected DEMO-PASS with SerialGC:\n{out}"
    assert "patched" in out,    f"Expected vtable patch log with SerialGC:\n{out}"


def test_heap_watermark_hooks_parallel_gc():
    """Agent must work (hook fires) under ParallelGC."""
    out, code = _run_demo_gc("-XX:+UseParallelGC")
    assert code == 0,           f"Parallel demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out,  f"Expected DEMO-PASS with ParallelGC:\n{out}"
    assert "patched" in out,    f"Expected vtable patch log with ParallelGC:\n{out}"
