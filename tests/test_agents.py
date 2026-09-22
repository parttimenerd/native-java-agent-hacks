"""
tests/test_agents.py — pytest harness for native-java-agent-hacks.

Requires: all agents built (`make build`), pytest installed.
Run: pytest tests/test_agents.py -v
"""
import subprocess
import os
import glob
import platform
import pytest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def lib_ext():
    return "dylib" if platform.system() == "Darwin" else "so"


def run(args, **kwargs):
    kwargs.setdefault("capture_output", True)
    kwargs.setdefault("text", True)
    kwargs.setdefault("timeout", 60)
    r = subprocess.run(args, **kwargs)
    return r.stdout + r.stderr, r.returncode


def agent(name):
    base = os.path.basename(name).replace('-', '_')
    return f"{REPO}/{name}/lib{base}.{lib_ext()}"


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
    "experiments/thread-dump-to-file-guard",
    "experiments/heap-dump-policy-guard",
    "experiments/heap-dump-redactor",
    "experiments/gc-cause-logger",
    "experiments/oom-notifier",
    "experiments/redefine-watcher",
    "experiments/explicit-gc-rate-limiter",
    "experiments/system-gc-interceptor",
    "experiments/gc-phase-tracer",
    "experiments/class-init-tracer",
    "experiments/vmstructs-probe",
    "experiments/structured-jvm-log-bridge",
    "experiments/attach-audit",
    "experiments/jfr-start-policy-guard",
    "experiments/heap-dumper-sanitizer",
    "experiments/heap-dumper-seam-probe",
    "experiments/heap-dump-hijack",
    "experiments/jfr-throttle-override",
    "experiments/jfr-gz-writer",
    "experiments/jit-logger",
    "experiments/memory-pool-faker",
    "experiments/thread-dump-spy",
    "experiments/exception-suppressor",
    "experiments/heap-watermark-cmd",
]


@pytest.mark.parametrize("agent_name", AGENTS)
def test_agent_builds(agent_name):
    out, code = run(["make", "-C", f"{REPO}/{agent_name}", "all"])
    assert code == 0, f"{agent_name} build failed:\n{out}"


# ── Slot descriptor verification ──────────────────────────────────────────────

def test_slot_descriptors_verified():
    """All canonical VtableSlot descriptors must pass against live libjvm."""
    import re
    dylib = f"{REPO}/hotpatch/libhotpatch_test.{lib_ext()}"
    out, code = run([
        "java", f"-agentpath:{dylib}", "-version",
    ])
    assert re.search(r"\d+ slot\(s\) checked, 0 failure\(s\)", out), \
        f"Expected 'N slot(s) checked, 0 failure(s)' in output:\n{out}"
    assert "FAIL" not in out, f"Slot descriptor failures:\n{out}"
    # Each required slot should be reported as OK
    for desc in ["JavaThread::is_hidden", "JavaThread::name",
                 "ThreadDumpDCmd::execute",
                 "ThreadDumpToFileDCmd::execute",
                 "G1CollectedHeap::do_full",
                 "VM_G1CollectForAllocation::doit", "VM_G1CollectFull::doit",
                 "defaultStream::write",
                 "VM_Operation::doit_prologue", "VM_Operation::doit_epilogue",
                 "SuspendThreadHandshake::do_thread",
                 "SystemGCDCmd::execute(DCmdSource",
                 "HeapDumpDCmd::execute",
                 "JfrConfigureFlightRecorderDCmd::execute"]:
        assert desc in out, f"Expected '{desc}' in slot descriptor output:\n{out}"
    # Optional: these JFR DCmd classes were renamed in some JDK builds
    for desc in ["JfrStartFlightRecordingDCmd::execute",
                 "JfrDumpFlightRecordingDCmd::execute",
                 "JfrStopFlightRecordingDCmd::execute"]:
        if desc not in out:
            import warnings
            warnings.warn(f"Optional slot not found (JDK-version dependent): {desc}")


# ── experiments/suspend-immunity ───────────────────────────────────────────────

def test_suspend_immunity():
    out, code = run(["make", "-C", f"{REPO}/experiments/suspend-immunity", "test"],
                    timeout=120)
    assert code == 0, f"suspend-immunity demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"


# ── experiments/system-gc-interceptor ──────────────────────────────────────────

def test_system_gc_interceptor():
    out, code = run(["make", "-C", f"{REPO}/experiments/system-gc-interceptor", "test"],
                    timeout=120)
    assert code == 0, f"system-gc-interceptor demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "SYSTEM-GC-INTERCEPTOR systemCalls=1 runtimeCalls=1" in out, \
        f"Expected interception counter output:\n{out}"


# ── experiments/gc-phase-tracer ────────────────────────────────────────────────

def test_gc_phase_tracer():
    out, code = run(["make", "-C", f"{REPO}/experiments/gc-phase-tracer", "test"],
                    timeout=120)
    assert code == 0, f"gc-phase-tracer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "GC-PHASE-TRACER" in out, f"Expected GC tracer summary:\n{out}"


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


# ── experiments/thread-dump-to-file-guard ──────────────────────────────────────

def test_thread_dump_to_file_guard():
    out, code = run(["make", "-C", f"{REPO}/experiments/thread-dump-to-file-guard", "test"],
                    timeout=120)
    assert code == 0, f"thread-dump-to-file-guard demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "blocked Thread.dump_to_file seq=1 source=AttachAPI" in out, \
        f"Expected block evidence:\n{out}"


# ── experiments/heap-dump-policy-guard ─────────────────────────────────────────

def test_heap_dump_policy_guard():
    out, code = run(["make", "-C", f"{REPO}/experiments/heap-dump-policy-guard", "test"],
                    timeout=120)
    assert code == 0, f"heap-dump-policy-guard demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "blocked GC.heap_dump seq=1 source=AttachAPI" in out, \
        f"Expected block evidence:\n{out}"


# ── experiments/heap-dump-redactor ─────────────────────────────────────────────

def test_heap_dump_redactor():
    out, code = run(["make", "-C", f"{REPO}/experiments/heap-dump-redactor", "test"],
                    timeout=120)
    assert code == 0, f"heap-dump-redactor demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "HEAP-DUMP-REDACTOR redacted=1 requestedExists=false redactedExists=true hasMagic=true hasNote=true" in out, \
        f"Expected sanitized placeholder summary:\n{out}"
    assert "redacted GC.heap_dump seq=1 source=AttachAPI" in out, \
        f"Expected redaction audit line:\n{out}"


# ── experiments/heap-dumper-seam-probe ─────────────────────────────────────────

def test_heap_dumper_seam_probe():
    out, code = run(["make", "-C", f"{REPO}/experiments/heap-dumper-seam-probe", "test"],
                    timeout=120)
    assert code == 0, f"heap-dumper-seam-probe demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "HEAP-DUMPER-SEAM-PROBE calls=1 exists=true" in out, \
        f"Expected lower seam summary:\n{out}"
    assert "[heap-dumper-seam-probe] VM_HeapDumper::doit seq=1 phase=before" in out, \
        f"Expected VM_HeapDumper before marker:\n{out}"
    assert "[heap-dumper-seam-probe] VM_HeapDumper::doit seq=1 phase=after" in out, \
        f"Expected VM_HeapDumper after marker:\n{out}"
    assert "Heap dump file created" in out, \
        f"Expected real HPROF creation to continue through forwarding seam:\n{out}"


# ── experiments/heap-dumper-sanitizer ─────────────────────────────────────────

def test_heap_dumper_sanitizer():
    out, code = run(["make", "-C", f"{REPO}/experiments/heap-dumper-sanitizer", "test"],
                    timeout=120)
    assert code == 0, f"heap-dumper-sanitizer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "GZ-DEMO-PASS" in out, f"Expected GZ-DEMO-PASS:\n{out}"
    assert "[hotpatch] heap-dumper-sanitizer: patched VM_HeapDumper::doit" in out, \
        f"Expected VM_HeapDumper::doit patch marker:\n{out}"
    assert "zeroedArrays=" in out and "zeroedBytes=" in out, \
        f"Expected zeroed-array counters in output:\n{out}"
    assert "arraySecretPresent=false" in out, \
        f"Expected primitive array element bytes to be zeroed in the HPROF:\n{out}"
    assert "gzArraySecretPresent=false" in out, \
        f"Expected primitive array element bytes to be zeroed in the gz HPROF:\n{out}"
    assert "ownerPresent=true" in out and "aliasPresent=true" in out, \
        f"Expected string/object content to survive in the HPROF:\n{out}"
    assert "markerPresent=true" in out, \
        f"Expected 0xDE HPROF-REDACT marker in plain dump:\n{out}"
    assert "injected 0xDE redact marker" in out, \
        f"Expected injection log line:\n{out}"
    assert "Heap dump file created [" in out, \
        f"Expected a real heap dump to be written to disk:\n{out}"


# ── experiments/class-init-tracer ──────────────────────────────────────────────

def test_class_init_tracer():
    out, code = run(["make", "-C", f"{REPO}/experiments/class-init-tracer", "test"],
                    timeout=120)
    assert code == 0, f"class-init-tracer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "CLASS-INIT-TRACER" in out, f"Expected class-init summary output:\n{out}"
    assert "mode=observe-only" in out, f"Expected observation-only scope marker:\n{out}"


# ── experiments/structured-jvm-log-bridge ──────────────────────────────────────

def test_structured_jvm_log_bridge():
    out, code = run(["make", "-C", f"{REPO}/experiments/structured-jvm-log-bridge", "test"],
                    timeout=120)
    assert code == 0, f"structured-jvm-log-bridge demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "STRUCTURED-JVM-LOG-BRIDGE" in out, f"Expected bridge summary output:\n{out}"
    assert "dropped=0" in out, f"Expected no dropped bridged records:\n{out}"


# ── experiments/attach-audit ───────────────────────────────────────────────────

def test_attach_audit():
    out, code = run(["make", "-C", f"{REPO}/experiments/attach-audit", "test"],
                    timeout=120)
    assert code == 0, f"attach-audit demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "ATTACH-AUDIT total=5" in out, f"Expected audit summary total:\n{out}"
    assert "threadPrint=3" in out, f"Expected exact observed threadPrint count:\n{out}"
    assert "internal=2" in out, f"Expected exact observed internal count:\n{out}"
    assert "attach=3" in out, f"Expected three attach-originated commands:\n{out}"
    assert "jfrStart=1" in out and "jfrStop=1" in out, \
        f"Expected JFR start/stop counters:\n{out}"
    assert "[attach-audit] seq=1 cmd=Thread.print source=AttachAPI(2) phase=before" in out, \
        f"Expected Thread.print attach audit line:\n{out}"
    assert "[attach-audit] seq=2 cmd=JFR.start source=AttachAPI(2) phase=before" in out, \
        f"Expected JFR.start attach audit line:\n{out}"
    assert "[attach-audit] seq=5 cmd=JFR.stop source=AttachAPI(2) phase=after" in out, \
        f"Expected JFR.stop completion audit line:\n{out}"
    assert "source=Internal(1)" in out, \
        f"Expected observed internal follow-on DCmd activity:\n{out}"
    assert "JFR file exists=true" in out, f"Expected JFR artifact confirmation:\n{out}"
    assert "JFR file size=" in out and "JFR file size=0" not in out, \
        f"Expected non-empty JFR artifact:\n{out}"


# ── experiments/jfr-start-policy-guard ─────────────────────────────────────────

def test_jfr_start_policy_guard():
    out, code = run(["make", "-C", f"{REPO}/experiments/jfr-start-policy-guard", "test"],
                    timeout=120)
    assert code == 0, f"jfr-start-policy-guard demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "JFR-START-POLICY-GUARD blockedStarts=2" in out, \
        f"Expected blocked counter summary:\n{out}"
    assert "blocked JFR.start seq=1 source=AttachAPI(2)" in out, \
        f"Expected JFR.start block audit line:\n{out}"
    assert "blocked JFR.start seq=2 source=AttachAPI(2)" in out, \
        f"Expected second JFR.start block audit line:\n{out}"
    assert "blockedFileExists=false" in out, \
        f"Expected no blocked JFR artifact to be created:\n{out}"
    assert "VtablePatch: applied" in out, \
        f"Expected explicit patch install evidence:\n{out}"
    assert "patch reverted on VMDeath (blocked starts=2)" in out, \
        f"Expected VMDeath cleanup evidence:\n{out}"


# ── experiments/jfr-gz-writer ─────────────────────────────────────────────────

def test_jfr_gz_writer():
    out, code = run(["make", "-C", f"{REPO}/experiments/jfr-gz-writer", "test"],
                    timeout=120)
    assert code == 0, f"jfr-gz-writer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "JFR-GZ-WRITER gzExists=true" in out, \
        f"Expected gz output file to exist:\n{out}"
    assert "JFR-GZ-WRITER rawExists=false" in out, \
        f"Expected raw .jfr NOT to have bulk data:\n{out}"
    assert "JFR-GZ-WRITER gzValid=true" in out, \
        f"Expected .jfr.gz to be valid gzip:\n{out}"
    assert "JFR-GZ-WRITER jfrMagic=true" in out, \
        f"Expected JFR FLR magic inside the gz:\n{out}"


# ── experiments/gc-cause-logger ────────────────────────────────────────────────

def test_gc_cause_logger():
    out, code = run(["make", "-C", f"{REPO}/experiments/gc-cause-logger", "test"],
                    timeout=120)
    assert code == 0, f"gc-cause-logger demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "GC-SUMMARY" in out, f"Expected GC summary output:\n{out}"
    assert "totalCount=" in out, f"Expected aggregate count in summary:\n{out}"


# ── experiments/oom-notifier ───────────────────────────────────────────────────

def test_oom_notifier():
    out, code = run(["make", "-C", f"{REPO}/experiments/oom-notifier", "test"],
                    timeout=120)
    assert code == 0, f"oom-notifier demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "OOM-NOTIFIER count=" in out, f"Expected OOM counter output:\n{out}"


# ── experiments/redefine-watcher ───────────────────────────────────────────────

def test_redefine_watcher():
    out, code = run(["make", "-C", f"{REPO}/experiments/redefine-watcher", "test"],
                    timeout=120)
    assert code == 0, f"redefine-watcher demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "WATCHER-SUMMARY" in out, f"Expected watcher summary output:\n{out}"
    assert "policy=no-redefine" in out, f"Expected policy sentinel text:\n{out}"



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
