"""
tests/test_agents.py — pytest harness for native-java-agent-hacks.

Requires: all agents built (`make build`), pytest installed.
Run: pytest tests/test_agents.py -v
"""
import subprocess
import os
import glob
import platform
import re
from pathlib import Path
import pytest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def agent_sources():
    """Return first-party C/C++ translation units that export Agent_OnLoad."""
    root = Path(REPO)
    ignored_parts = {".git", "build", "build-local", "target", "node_modules"}
    sources = []
    for suffix in ("*.c", "*.cc", "*.cpp", "*.cxx"):
        for source in root.rglob(suffix):
            if ignored_parts.intersection(source.relative_to(root).parts):
                continue
            if "Agent_OnLoad(" in source.read_text(errors="replace"):
                sources.append(source)
    return sorted(set(sources))


def test_every_agent_has_an_unload_fallback():
    missing = [
        str(source.relative_to(REPO))
        for source in agent_sources()
        if "Agent_OnUnload(" not in source.read_text(errors="replace")
    ]
    assert not missing, (
        "Every source exporting Agent_OnLoad must export Agent_OnUnload; missing:\n"
        + "\n".join(missing)
    )


def test_no_bare_vtable_slot_numbers():
    """Vtable slot indices must come from hp::find_vtable_slot, never literals."""
    bad = []
    pat = re.compile(r"\b[A-Za-z_]*SLOT_[A-Z0-9_]*\s*=\s*\d+")
    for source in agent_sources():
        for i, line in enumerate(source.read_text(errors="replace").splitlines(), 1):
            if pat.search(line) and not line.strip().startswith(("*", "/", "//")):
                bad.append(f"{source.relative_to(REPO)}:{i}: {line.strip()}")
    assert not bad, (
        "Hardcoded vtable slot numbers — use hp::VtableSlot + "
        "hp::find_vtable_slot instead:\n" + "\n".join(bad)
    )


# Bare HP_SLOT/HP_FN (no _ARGS) is only permitted where the target symbol is a
# verified single zero-arg overload — anything with parameters or overloads must
# use the _ARGS variants so the demangler anchor disambiguates at load time.
# Entries below were each verified against the demangled libjvm symbol table.
VERIFIED_ZERO_ARG_SINGLE_OVERLOAD = {
    "DumpWriter::flush",
    "G1EdenPool::get_memory_usage",
    "JfrChunkWriter::close",
    "JfrRepository::chunkwriter",
    "JfrRepository::instance",
    "JfrSafepointClearVMOperation::doit",
    "JfrSafepointWriteVMOperation::doit",
    "VM_G1CollectForAllocation::doit",
    "VM_G1CollectFull::doit",
    "VM_G1PauseCleanup::doit",
    "VM_G1PauseConcurrent::doit",
    "VM_G1PauseConcurrent::doit_epilogue",
    "VM_G1PauseRemark::doit",
    "VM_G1TryInitiateConcMark::doit",
    "VM_GC_Operation::doit_epilogue",
    "VM_GC_Sync_Operation::doit_epilogue",
    "VM_HeapDumper::doit",
    "VM_Operation::doit_epilogue",
    "VM_Operation::doit_prologue",
    "VM_ShenandoahOperation::doit_epilogue",
    "VM_ShenandoahReferenceOperation::doit_epilogue",
    "VM_ThreadDump::doit",
    "VM_ZOperation::doit_epilogue",
}


def test_unanchored_hp_macros_are_verified_zero_arg_single_overloads():
    """Bare HP_SLOT/HP_FN (without _ARGS) must target a verified zero-arg,
    single-overload symbol — everything else needs an argument anchor."""
    pat = re.compile(r"HP_(?:SLOT|FN|SLOT_INHERITED)\(([^)]*)\)")
    bad = []
    for source in agent_sources():
        for i, line in enumerate(source.read_text(errors="replace").splitlines(), 1):
            if "_ARGS" in line:
                continue
            m = pat.search(line)
            if not m:
                continue
            args = [a.strip() for a in m.group(1).split(",")]
            if len(args) < 2:
                continue
            # last two args are (class, method) for every variant
            target = f"{args[-2]}::{args[-1]}"
            if target not in VERIFIED_ZERO_ARG_SINGLE_OVERLOAD:
                bad.append(f"{source.relative_to(REPO)}:{i}: {target}")
    assert not bad, (
        "Unanchored HP_SLOT/HP_FN on symbols not verified as zero-arg, "
        "single-overload — use the _ARGS variants with an argument anchor "
        "(or verify and extend VERIFIED_ZERO_ARG_SINGLE_OVERLOAD):\n" + "\n".join(bad)
    )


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
    "tty-hijack",
    "npe-stub",
    "hotpatch",
    "safepoint-logger",
    "jit-suppressor",
    "method-call-counter",
    "experiments/suspend-immunity",
    "experiments/intrinsic-killer",
    "experiments/dcmd-policy",
    "experiments/system-gc-interceptor",
    "experiments/vmstructs-probe",
    "experiments/structured-jvm-log-bridge",
    "experiments/heap-dumper-sanitizer",
    "experiments/jfr-throttle-override",
    "experiments/jfr-gz-writer",
    "experiments/jit-logger",
    "experiments/memory-pool-faker",
    "experiments/thread-dump-spy",
    "experiments/exception-suppressor",
]


@pytest.mark.parametrize("agent_name", AGENTS)
def test_agent_builds(agent_name):
    out, code = run(["make", "-C", f"{REPO}/{agent_name}", "all"])
    assert code == 0, f"{agent_name} build failed:\n{out}"


# ── Vtable slot verification ─────────────────────────────────────────────────

def test_vtable_slots_verified():
    """All canonical VtableSlot definitions must pass against live libjvm."""
    import re
    dylib = f"{REPO}/hotpatch/libhotpatch_test.{lib_ext()}"
    out, code = run([
        "java", f"-agentpath:{dylib}", "-version",
    ])
    assert re.search(r"\d+ slot\(s\) checked, 0 failure\(s\)", out), \
        f"Expected 'N slot(s) checked, 0 failure(s)' in output:\n{out}"
    assert "FAIL" not in out, f"Vtable slot failures:\n{out}"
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


# ── method-call-counter ───────────────────────────────────────────────────────

def test_method_call_counter():
    out, code = run(["make", "-C", f"{REPO}/method-call-counter", "test"],
                    timeout=120)
    if "SKIP-ARCH" in out:
        import pytest
        pytest.skip("method-call-counter is aarch64-only")
    assert code == 0, f"method-call-counter demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    # exact counts: 3 interpreted calls survive the C1 threshold thanks to
    # not-compilable marking; work2's 5000 calls include c2i-adapter dispatches
    assert "METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003" in out, \
        f"Expected exact per-method counts:\n{out}"
    # entry points are restored before VMDeath returns
    assert "reverted 2 Method* patch(es)" in out, f"Missing VMDeath revert:\n{out}"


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


# ── experiments/heap-dumper-sanitizer ─────────────────────────────────────────

def test_heap_dumper_sanitizer():
    out, code = run(["make", "-C", f"{REPO}/experiments/heap-dumper-sanitizer", "test"],
                    timeout=120)
    assert code == 0, f"heap-dumper-sanitizer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "GZ-DEMO-PASS" in out, f"Expected GZ-DEMO-PASS:\n{out}"
    assert "MXBEAN-DEMO-PASS" in out, f"Expected MXBEAN-DEMO-PASS:\n{out}"
    assert "OVERLAP-PASS" in out, f"Expected overlap serialization coverage to pass:\n{out}"
    assert "MIXED-OVERLAP-PASS" in out, f"Expected mixed jcmd/MXBean overlap coverage to pass:\n{out}"
    assert "PARALLEL-DEMO-PASS" in out, f"Expected multi-worker parallel heap dump coverage to pass:\n{out}"
    assert "PARALLEL-SCENARIO" in out and "multiWorker=true" in out and "degradedFlushes=0" in out, \
        f"Expected direct multi-worker heap dump sanitized with no degraded flushes:\n{out}"
    assert "FAIL-CLOSED-PASS" in out, f"Expected fail-closed coverage to pass:\n{out}"
    assert "MXBEAN-FAIL-CLOSED-PASS" in out, f"Expected MXBean fail-closed coverage to pass:\n{out}"
    assert "OVERLAP-SCENARIO" in out and "allSuccessesSanitized=true" in out and "serializedOutcomeOkay=true" in out, \
        f"Expected concurrent jcmd requests to yield only sanitized serialized outcomes, with optional attach-layer rejection:\n{out}"
    assert "MIXED-OVERLAP-SCENARIO" in out and "mxSanitized=true" in out and "serializedOutcomeOkay=true" in out, \
        f"Expected mixed jcmd and MXBean overlap to yield only sanitized serialized outcomes:\n{out}"
    assert "requestedExists=false requestedSize=-1 blockedRequests=1 zeroedArrays=0 zeroedBytes=0" in out, \
        f"Expected forced flush-patch failure to refuse the dump before any file reached disk:\n{out}"
    assert "MXBEAN-HEAP-DUMPER-SANITIZER" in out and "arraySecretPresent=false" in out and "markerPresent=true" in out, \
        f"Expected HotSpotDiagnosticMXBean.dumpHeap() to produce a sanitized dump too:\n{out}"
    assert "HeapDumpDCmd::execute" in out, \
        f"Expected command-layer guard patch marker:\n{out}"
    assert "[hotpatch] heap-dumper-sanitizer: patched VM_HeapDumper::doit" in out, \
        f"Expected VM_HeapDumper::doit patch marker:\n{out}"
    assert "zeroedArrays=" in out and "zeroedBytes=" in out, \
        f"Expected zeroed-array counters in output:\n{out}"
    assert "arraySecretPresent=false" in out, \
        f"Expected primitive array element bytes to be zeroed in the HPROF:\n{out}"
    assert "gzArraySecretPresent=false" in out, \
        f"Expected primitive array element bytes to be zeroed in the gz HPROF:\n{out}"
    assert "counterScopeLooksRight=true" in out, \
        f"Expected plain-dump counters to stay scoped and not double-count pre-dump traffic:\n{out}"
    assert "ownerPresent=true" in out and "aliasPresent=true" in out, \
        f"Expected string/object content to survive in the HPROF:\n{out}"
    assert "markerPresent=true" in out, \
        f"Expected 0xDE HPROF-REDACT marker in plain dump:\n{out}"
    assert "injected 0xDE redact marker" in out, \
        f"Expected injection log line:\n{out}"
    assert "Heap dump file created [" in out, \
        f"Expected a real heap dump to be written to disk:\n{out}"


# ── experiments/structured-jvm-log-bridge ──────────────────────────────────────

def test_structured_jvm_log_bridge():
    out, code = run(["make", "-C", f"{REPO}/experiments/structured-jvm-log-bridge", "test"],
                    timeout=120)
    assert code == 0, f"structured-jvm-log-bridge demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "STRUCTURED-JVM-LOG-BRIDGE" in out, f"Expected bridge summary output:\n{out}"
    assert "dropped=0" in out, f"Expected no dropped bridged records:\n{out}"


# ── experiments/dcmd-policy ─────────────────────────────────────────────────────

def test_dcmd_policy_enforces_all_modes():
    out, code = run(["make", "-C", f"{REPO}/experiments/dcmd-policy", "test"], timeout=180)
    assert code == 0, f"dcmd-policy demo failed:\n{out}"
    assert out.count("DEMO-PASS") == 2, f"Expected both scenarios to pass:\n{out}"
    # scenario main: rate-limit window expiry proven (allowed,blocked,allowed-again)
    assert "system_gc=2/1" in out and "allowed=3 blocked=3" in out, \
        f"Expected scenario-main counters:\n{out}"
    # scenario jfr: first JFR.start allowed, repeat blocked; the refused
    # Thread.print policy also blocks JFR's internal periodic thread-dump dcmd —
    # visible in the per-source histogram folded in from attach-audit
    assert "jfr_start=1/1" in out, f"Expected scenario-jfr counters:\n{out}"
    assert re.search(r"src_internal=[1-9]", out), \
        f"Expected internal-source dcmd calls in by-source histogram:\n{out}"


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


# ── tty-hijack ────────────────────────────────────────────────────────────────

def test_tty_hijack_writes_gz(tmp_path):
    # A workload class, not `-version`: the capture must be non-empty, so the
    # gz must actually exist after this specific run — no stale artifacts.
    import gzip
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}=quiet",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    assert code == 0, f"tty-hijack run exited {code}:\n{out}"
    gz_files = list(tmp_path.glob("tty_hijack_*.log.gz"))
    assert gz_files, f"Expected tty_hijack_*.log.gz in cwd:\n{out}"
    assert os.path.getsize(gz_files[0]) > 0, "gz file is empty"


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
        "java", "-Xmx2g", "-Xms64m",
        "-Xlog:gc*:stdout:time",
        f"-agentpath:{REPO}/gc-toggle/libgc_toggle.dylib",
        "-cp", f"{REPO}/gc-toggle", "GcToggle",
    ], timeout=90)
    assert code == 0, f"gc-toggle exited {code}:\n{out}"
    assert "GC re-enabled" in out, f"Expected 'GC re-enabled' in output:\n{out}"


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


# ── Behavior tests for agents previously covered by build-only checks ────────


def _run_agent_demo(dir_name, class_name, extra_java=None, agent_opts="", timeout=90):
    """Run an agent demo: java -agentpath:<agent>[=opts] -cp <dir> <class>."""
    lib = agent(dir_name)
    cp = f"{REPO}/{dir_name}"
    cmd = ["java", f"-agentpath:{lib}{agent_opts}"]
    cmd += extra_java or []
    cmd += ["-cp", cp, class_name]
    return run(cmd, timeout=timeout)


def test_allocation_tracker_prints_stats():
    out, code = _run_agent_demo("allocation-tracker", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "successfully patched G1CollectedHeap::mem_allocate()" in out, \
        f"Expected mem_allocate patch confirmation:\n{out}"
    assert "successfully patched G1CollectedHeap::allocate_new_tlab()" in out, \
        f"Expected allocate_new_tlab patch confirmation:\n{out}"
    assert "allocation_tracker statistics (VMDeath):" in out, \
        f"Missing stats dump (VMDeath cleanup path):\n{out}"
    # The demo must produce non-zero counts on BOTH allocation paths — a
    # zero here means the patch is installed but intercepting nothing.
    assert re.search(r"slow-path \(mem_allocate\) allocations: [1-9]", out), out
    assert re.search(r"TLAB refills \(allocate_new_tlab\): *[1-9]", out), out
    assert "PASS: allocation-tracker demo completed" in out, out

def test_jfr_throttle_override_patches_and_reverts():
    out, code = _run_agent_demo("experiments/jfr-throttle-override", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "jfr-throttle-override: JfrEventThrottler::next_window_params" in out, \
        f"Missing patch log:\n{out}"
    assert re.search(r"\d+ window boundaries intercepted; patch reverted", out), \
        f"Missing VMDeath revert log:\n{out}"
    assert "Demo done." in out, out


def test_jit_logger_sees_c2_compilations():
    out, code = _run_agent_demo(
        "experiments/jit-logger", "Demo",
        extra_java=["-XX:+TieredCompilation", "-XX:CompileThreshold=100"])
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "jit-logger: C2Compiler::compile_method patched at slot 4" in out, \
        f"Missing patch log:\n{out}"
    assert re.search(r"#\d+\s+bci=\d+", out), \
        f"Expected at least one compilation entry:\n{out}"
    m = re.search(r"(\d+) compilations observed; patch reverted", out)
    assert m and int(m.group(1)) >= 1, f"Missing compile counter:\n{out}"


def test_memory_pool_faker_deflates_eden_stats():
    out, code = _run_agent_demo("experiments/memory-pool-faker", "Demo",
                          extra_java=["-XX:+UseG1GC"])
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "memory-pool-faker: G1EdenPool::get_memory_usage patched at slot 4" in out, \
        f"Missing patch log:\n{out}"
    m = re.search(r"(\d+) get_memory_usage calls intercepted; patch reverted", out)
    assert m and int(m.group(1)) >= 1, f"Missing intercept counter:\n{out}"
    assert "Demo done." in out, out


def test_thread_dump_spy_observes_dumps():
    out, code = _run_agent_demo("experiments/thread-dump-spy", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "thread-dump-spy: VM_ThreadDump::doit patched at slot 0" in out, \
        f"Missing patch log:\n{out}"
    assert re.search(r"VM_ThreadDump::doit\(\) #\d+", out), \
        f"Expected at least one live dump observation:\n{out}"
    m = re.search(r"(\d+) thread dump\(s\) observed; patch reverted", out)
    assert m and int(m.group(1)) >= 1, f"Missing dump counter:\n{out}"
    assert "Demo done." in out, out


def test_vmstructs_probe_resolves_fields():
    """Probe must resolve gHotSpotVMStructs offsets for HeapDump/DCmd fields."""
    out, code = run([
        "java",
        f"-agentpath:{agent('experiments/vmstructs-probe')}=HeapDump,DCmd,file,path,output,name",
        "-version",
    ])
    assert code == 0, f"probe run exited {code}:\n{out}"
    assert "vmstructs-probe: matches=" in out, f"Missing match summary:\n{out}"


def test_exception_suppressor_suppresses_async_exception():
    """Injector throws an async exception at main(); suppressor must swallow it."""
    d = "experiments/exception-suppressor"
    out, code = run([
        "java",
        f"-agentpath:{REPO}/{d}/libexception_suppressor.{lib_ext()}",
        f"-agentpath:{REPO}/{d}/libinjector.{lib_ext()}",
        "-cp", f"{REPO}/{d}", "Demo",
    ], timeout=90)
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out, f"Suppression failed:\n{out}"
    # All 5 injected exception types must be intercepted, and the patch reverted.
    assert "5 exception(s) suppressed; patch reverted" in out, out


# ════════════════════════════════════════════════════════════════════════════
# Hardening suite — rule-6 runtime proof, option modes, negative baselines,
# value-level assertions.
# ════════════════════════════════════════════════════════════════════════════

# ── Universal: every dispatch-patching agent visibly reverts on VMDeath ─────
# Exempt: vmstructs-probe (pure introspection, installs nothing),
#         jit-suppressor (sets per-method bits only — sees a separate test),
#         npe-stub mode 2 (documented crash demo).

REVERT_CASES = [
    ("gc-toggle",                          r"gc-toggle: [1-9]\d* patches reverted"),
    ("thread-hider",                       r"VMDeath — all vtables restored"),
    ("thread-namer",                       r"thread-namer: [1-9]\d* instance vtable\(s\) restored on VMDeath"),
    # tty-hijack runs its make test with =quiet (marker suppressed) — its
    # revert proof lives in test_tty_hijack_gz_contains_real_tty_output.
    ("safepoint-logger",                   r"safepoint-logger: patches reverted"),
    ("method-call-counter",                r"method-call-counter: reverted [1-9]\d* Method\* patch"),
    ("allocation-tracker",                 r"allocation-tracker: [12] patches reverted"),
    ("heap-watermark-hooks",               r"heap-watermark-hooks: [1-9]\d* GC checks, [1-9]\d* hook firings"),
    ("experiments/suspend-immunity",       r"suspend-immunity: patch reverted on VMDeath"),
    ("experiments/intrinsic-killer",       r"intrinsic-killer: patch reverted on VMDeath \([1-9]\d* intrinsics denied"),
    ("experiments/dcmd-policy",            r"dcmd-policy: reverted all patches on VMDeath"),
    ("experiments/system-gc-interceptor",  r"system-gc-interceptor: reverted patches on VMDeath \(system=[1-9]"),
    ("experiments/structured-jvm-log-bridge", r"structured-jvm-log-bridge: reverted on VMDeath \(seen=[1-9]"),
    ("experiments/heap-dumper-sanitizer",  r"heap-dumper-sanitizer: reverted on VMDeath"),
    ("experiments/jfr-throttle-override",  r"jfr-throttle-override: [1-9]\d* window boundaries intercepted; patch reverted"),
    ("experiments/jfr-gz-writer",          r"VtablePatch: reverted"),
    ("experiments/jit-logger",             r"jit-logger: [1-9]\d* compilations observed; patch reverted"),
    ("experiments/memory-pool-faker",      r"memory-pool-faker: [1-9]\d* get_memory_usage calls intercepted; patch reverted"),
    ("experiments/thread-dump-spy",        r"thread-dump-spy: [1-9]\d* thread dump\(s\) observed; patch reverted"),
    ("experiments/exception-suppressor",   r"exception-suppressor: [1-9]\d* exception\(s\) suppressed; patch reverted"),
]


@pytest.mark.parametrize("agent_dir, marker", REVERT_CASES)
def test_every_patch_agent_reverts_on_vmdeath(agent_dir, marker):
    """make test must exit 0 AND print the agent's VMDeath revert marker with
    non-zero activity — proof the JVM is left unmodified (rule 6)."""
    out, code = run(["make", "-C", f"{REPO}/{agent_dir}", "test"], timeout=420)
    assert code == 0, f"{agent_dir} make test failed:\n{out}"
    assert re.search(marker, out), \
        f"{agent_dir}: missing non-zero VMDeath revert marker /{marker}/:\n{out}"


# ── gc-toggle: prove GC is really blocked while disabled ─────────────────────

def test_gc_toggle_blocks_all_gc_while_disabled():
    out, code = run([
        "java", "-Xmx2g", "-Xms64m",
        "-Xlog:gc*:stdout:level,tags",
        f"-agentpath:{agent('gc-toggle')}",
        "-cp", f"{REPO}/gc-toggle", "GcToggle",
    ], timeout=90)
    assert code == 0, f"gc-toggle exited {code}:\n{out}"
    assert out.index("GC disabled: true") < out.index("GC re-enabled"), out
    disabled = out[out.index("GC disabled: true"):out.index("GC re-enabled")]
    assert "[gc" not in disabled.lower(), \
        f"GC ran while supposedly disabled:\n{disabled}"
    after = out[out.index("GC re-enabled"):]
    assert "[gc" in after.lower(), f"No GC observed after re-enable:\n{after}"
    assert "Done. GC ran successfully." in out, out


def test_gc_toggle_overflow_falls_back_to_real_gc():
    """With GC suppressed and the heap full, the fallback region allocation
    fails — the agent must forward the op to the real collector rather than
    silently returning null (which would OOM the JVM without any GC attempt
    ever running)."""
    out, code = run([
        "java", "-Xmx96m", "-Xms16m",
        f"-agentpath:{agent('gc-toggle')}=quiet",
        "-cp", f"{REPO}/gc-toggle", "GcToggleOverflow",
    ], timeout=90)
    assert code == 0, f"overflow demo exited {code}:\n{out}"
    m = re.search(r"^suppressed=(\d+) forwarded=(\d+) oom=true$", out, re.M)
    assert m, f"missing counter line:\n{out}"
    assert int(m.group(1)) >= 1, f"no ops suppressed — hook inactive:\n{out}"
    assert int(m.group(2)) >= 1, \
        f"fallback alloc failed but no real GC was forwarded:\n{out}"
    assert "OVERFLOW-PASS" in out, out


# ── tty-hijack: validate captured payload, not just the file ─────────────────

def test_tty_hijack_gz_contains_real_tty_output(tmp_path):
    import gzip
    # A real workload (Test) — `java -version` exits too early and the capture
    # would be empty, which is exactly what this test must not accept.
    # Not quiet here: this also proves the VMDeath revert marker (tty-hijack's
    # own `make test` runs with =quiet, so the marker only shows unquieted).
    out, code = run([
        "java",
        f"-agentpath:{agent('tty-hijack')}",
        "-XX:+PrintCompilation", "-Xlog:disable",
        "-cp", f"{REPO}/tty-hijack", "Test",
    ], cwd=tmp_path, timeout=60)
    gz_files = list(tmp_path.glob("tty_hijack_*.log.gz"))
    assert gz_files, f"No tty_hijack_*.log.gz written to cwd:\n{out}"
    data = gzip.decompress(gz_files[0].read_bytes())
    assert len(data) > 0, "captured tty buffer is empty"
    assert b"::" in data, \
        f"gzip does not look like captured compiler output: {data[:200]!r}"
    assert "tty-hijack: patch reverted on VMDeath" in out, \
        f"Missing VMDeath revert marker:\n{out}"


def test_tty_hijack_ws_malformed_headers_do_not_crash_jvm(tmp_path):
    """Regression: a header like 'X:' (no space after the colon) made the
    HTTP parser call substr(colon+2) → std::out_of_range → uncaught →
    std::terminate on the handler thread → whole JVM aborts.  Remote input
    must never be able to take down the VM."""
    import socket
    import time

    sleeper = tmp_path / "Sleeper.java"
    sleeper.write_text(
        "public class Sleeper { public static void main(String[] a)"
        " throws Exception { Thread.sleep(60000); } }")
    port = 27655
    proc = subprocess.Popen([
        "java",
        f"-agentpath:{REPO}/tty-hijack/libtty_hijack_ws.{lib_ext()}"
        f"=port={port},quiet",
        str(sleeper),
    ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
       text=True, cwd=tmp_path)
    try:
        # Wait for the WS server to start listening.
        sock = None
        for _ in range(100):
            try:
                sock = socket.create_connection(("127.0.0.1", port), timeout=0.3)
                break
            except OSError:
                assert proc.poll() is None, \
                    f"JVM exited before accepting connections (rc={proc.returncode})"
                time.sleep(0.1)
        assert sock, "tty-hijack-ws server never started listening"
        # Malformed upgrade request: bare 'X:' header + no-space values.
        sock.sendall(b"GET / HTTP/1.1\r\nHost:localhost\r\nX:\r\n"
                     b"Upgrade:websocket\r\nConnection:keep-alive\r\n\r\n")
        try:
            sock.recv(4096)
        except OSError:
            pass
        sock.close()
        time.sleep(0.5)
        assert proc.poll() is None, \
            "JVM died handling a malformed header — std::terminate regression"
        # Second connection still served: the server thread itself survived.
        sock2 = socket.create_connection(("127.0.0.1", port), timeout=2)
        sock2.close()
    finally:
        proc.terminate()
        try:
            proc.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()


# ── npe-stub ─────────────────────────────────────────────────────────────────

def test_npe_stub_mode0_loads_gracefully():
    """Mode 0 either rewrites the NPE stub (JVM-version dependent) or disables
    itself gracefully; either way the JVM must survive and the app must run."""
    out, code = run([
        "java", f"-agentpath:{REPO}/npe-stub/libnpe_hijack_mode0.{lib_ext()}",
        "-cp", f"{REPO}/npe-stub", "TestNPE", "0",
    ], timeout=60)
    assert code == 0, f"mode 0 run exited {code}:\n{out}"
    patched = "MODE 0:" in out or "stub patched" in out
    disabled = "not found" in out or "disabling" in out
    assert patched or disabled, f"Agent neither patched nor cleanly disabled:\n{out}"
    assert "Caught" in out, f"App did not run to its catch block:\n{out}"


# ── thread-namer: name shape + uniqueness ────────────────────────────────────

def test_thread_namer_produces_distinct_adjective_noun_names():
    out, code = run([
        "java", f"-agentpath:{agent('thread-namer')}",
        "-cp", f"{REPO}/thread-namer", "ThreadNamer",
    ], timeout=90)
    assert code == 0, f"thread-namer exited {code}:\n{out}"
    names = set(re.findall(r"→ ([a-z]+-[a-z]+)\s*$", out, re.M))
    assert len(names) >= 4, \
        f"Expected >= 4 distinct adjective-noun thread names, got {names}:\n{out}"


# ── allocation-tracker: option modes + non-G1 resilience ─────────────────────

def test_allocation_tracker_quiet_mode_suppresses_agent_output():
    out, code = _run_agent_demo("allocation-tracker", "Demo", agent_opts="=quiet")
    assert code == 0, f"quiet run exited {code}:\n{out}"
    assert "[hotpatch]" not in out, f"quiet mode leaked agent log lines:\n{out}"
    # The Java-side PASS line is independent of agent verbosity
    assert "PASS: allocation-tracker demo completed" in out, out


def test_allocation_tracker_survives_serial_gc():
    """With a non-G1 collector the G1 hooks never fire, but the agent must not
    crash the JVM and the demo must still complete."""
    out, code = _run_agent_demo(
        "allocation-tracker", "Demo", extra_java=["-Xmx128m", "-XX:+UseSerialGC"])
    assert code == 0, f"SerialGC run exited {code}:\n{out}"
    assert "PASS: allocation-tracker demo completed" in out, out


# ── exception-suppressor: negative baseline (proves the positive isn't vacuous)

def test_exception_suppressor_injector_only_fails():
    d = "experiments/exception-suppressor"
    out, code = run([
        "java", f"-agentpath:{REPO}/{d}/libinjector.{lib_ext()}",
        "-cp", f"{REPO}/{d}", "Demo",
    ], timeout=90)
    assert code != 0, f"injector-only run unexpectedly succeeded:\n{out}"
    # The intro text mentions DEMO-PASS as guidance; no standalone PASS line.
    assert not re.search(r"^DEMO-PASS$", out, re.M), out
    assert "DEMO-FAIL" in out, f"Expected DEMO-FAIL:\n{out}"


# ── safepoint-logger: line format ────────────────────────────────────────────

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


# ── memory-pool-faker: exact 100x deflation of the observed value ────────────

def test_memory_pool_faker_deflates_by_exactly_100x():
    out, code = _run_agent_demo(
        "experiments/memory-pool-faker", "Demo",
        extra_java=["-XX:+UseG1GC", "-Xmx256m"])
    assert code == 0, f"demo exited {code}:\n{out}"
    real = re.search(r"real: init=\d+ used=\d+ committed=(\d+)", out)
    assert real, f"No real-committed log line:\n{out}"
    row = re.search(r"^G1 Eden Space\s+\d+\s+(\d+)\s+(\d+)\s*$", out, re.M)
    assert row, f"No 'G1 Eden Space' JMX row:\n{out}"
    used_kb, committed_kb = int(row.group(1)), int(row.group(2))
    faked_committed = committed_kb * 1024
    real_committed = int(real.group(1))
    # faked value must be real/100 (allow one KiB of rounding wiggle)
    assert abs(faked_committed * 100 - real_committed) < 100 * 1024, \
        f"faked committed {faked_committed} != real/100 ({real_committed}):\n{out}"
    assert used_kb <= committed_kb, f"used {used_kb} > committed {committed_kb}:\n{out}"


# ── structured-jvm-log-bridge: counter consistency ───────────────────────────

def test_structured_jvm_log_bridge_counters():
    out, code = run(["make", "-C", f"{REPO}/experiments/structured-jvm-log-bridge", "test"],
                    timeout=180)
    assert code == 0, f"demo failed:\n{out}"
    m = re.search(r"seen=([1-9]\d*) emitted=([1-9]\d*) dropped=(\d+)", out)
    assert m, f"Missing counter line:\n{out}"
    seen, emitted, dropped = int(m.group(1)), int(m.group(2)), int(m.group(3))
    assert emitted <= seen, f"emitted {emitted} > seen {seen}:\n{out}"
    assert dropped == 0, f"dropped {dropped} != 0:\n{out}"


# ── jit-suppressor: shutdown accounting ──────────────────────────────────────

def test_jit_suppressor_counts_suppressions_at_shutdown():
    out, code = run([
        "java", "-XX:+PrintCompilation",
        f"-agentpath:{agent('jit-suppressor')}",
        "-cp", f"{REPO}/jit-suppressor", "JitSuppressorDemo",
    ], timeout=90)
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(
        r"VM shutting down \([1-9]\d* method\(s\) marked not-compilable\)", out), \
        f"Missing non-zero shutdown counter:\n{out}"


# ── source hygiene: rule 9 — no raw symbol literals at call sites ─────────────

# Mangled Itanium names and the private C/JNI names the agents look up.
SYMBOL_LITERAL_RE = re.compile(r'"(_{1,2}Z[A-Za-z0-9_$]+|'
                               r'_JVM_GC|JVM_GC|_tty|'
                               r'jmm_[A-Za-z0-9_$]+|_gHotSpot[A-Za-z0-9_$]+)"')

# Allowed: raw literals only inside an HP_MANGLE/HP_CSYM declaration (the
# literal may sit on a continuation line). Everything else — call sites,
# candidate tables, comments are fine — must reference the named constant.


def strip_trailing_comment(line):
    """Cut a // or /* comment that starts outside a string literal."""
    in_str = False
    esc = False
    for i, ch in enumerate(line):
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        elif ch == '"':
            in_str = True
        elif ch == "/" and line[i + 1:i + 2] in ("/", "*"):
            return line[:i]
    return line


# Directories never scanned by the hygiene gates: VCS metadata and build
# outputs (including build*/ variants such as build-jdk24 and build-local).
HYGIENE_SKIP_PARTS = {".git", "target", "node_modules"}


def hygiene_sources(root):
    """Yield (relpath, abspath) for every scanable C/C++ file under `root`."""
    for d, dirs, files in os.walk(root):
        dirs[:] = [x for x in dirs
                   if x not in HYGIENE_SKIP_PARTS and not x.startswith("build")]
        for f in sorted(files):
            if f.endswith((".cpp", ".h")):
                p = os.path.join(d, f)
                yield os.path.relpath(p, root), p


def _is_test_or_bench(rel):
    # hotpatch/tests and hotpatch_bench define their own fixture classes and
    # may reference their mangled names / raw glue directly.
    return rel.startswith("hotpatch/tests/") or rel == "hotpatch/hotpatch_bench.cpp"


def raw_symbol_offenders(root):
    """Rule 9 violations: raw symbol literals outside HP_MANGLE/HP_CSYM."""
    offenders = []
    for rel, p in hygiene_sources(root):
        if _is_test_or_bench(rel):
            continue
        in_sym_macro = False
        for line_no, line in enumerate(
                open(p, encoding="utf-8", errors="replace"), 1):
            stripped = line.strip()
            if "HP_MANGLE(" in line or "HP_CSYM(" in line:
                in_sym_macro = True
            if in_sym_macro:
                if '");' in line:
                    in_sym_macro = False
                continue
            if stripped.startswith(("//", "/*", "*")):
                continue
            code = strip_trailing_comment(line)
            for m in SYMBOL_LITERAL_RE.finditer(code):
                # Bare "__ZTV"/"_ZTV" are vtable-mangling prefix fragments
                # (make_vtable_sym builder), not resolvable symbols.
                if m.group(1) in ("__ZTV", "_ZTV"):
                    continue
                offenders.append(f"{rel}:{line_no}: {stripped}")
    return offenders


def test_no_raw_symbol_literals_outside_hp_declaration_macros():
    """AGENTS.md rule 9: symbol strings are declared once via HP_MANGLE /
    HP_CSYM with a demangled comment; call sites pass the named constant."""
    offenders = raw_symbol_offenders(REPO)
    assert not offenders, \
        "raw symbol literals at call sites — declare via HP_MANGLE/HP_CSYM:\n" \
        + "\n".join(offenders)


# ── source hygiene: checked JVMTI glue via the hotpatch helpers ───────────────

# Agent sources must route event/callback registration through the checked
# helpers in hotpatch/hotpatch_jni.h (hp::setup_events / hp::enable_events /
# hp::set_event_callbacks / hp::add_capabilities) instead of calling the raw
# JVMTI functions and dropping their return values — an unchecked failure
# turns the agent into a silent no-op.
#
# Exemptions: hotpatch/hotpatch_jni.h defines the wrappers, hotpatch tests and
# the bench are not agents, and npe-stub/npe_hijack.cpp's mode-1 section
# intentionally logs the raw JVMTI error codes for its mode decisions.
EVENT_GLUE_ALLOWLIST = {
    "hotpatch/hotpatch_jni.h",
    "npe-stub/npe_hijack.cpp",
}

EVENT_GLUE_RE = re.compile(r"->(SetEventCallbacks|SetEventNotificationMode)\(")
# Calls to the JVMTI functions (a->b()) — field accesses like "...->VMDeath"
# are scoped out by looking behind/beside the arrow, so only real calls with
# an identifier before the arrow count.


def event_glue_offenders(root):
    """Rule 10 violations: raw SetEventCallbacks/SetEventNotificationMode calls."""
    offenders = []
    for rel, p in hygiene_sources(root):
        if _is_test_or_bench(rel) or rel in EVENT_GLUE_ALLOWLIST:
            continue
        for line_no, line in enumerate(
                open(p, encoding="utf-8", errors="replace"), 1):
            stripped = strip_trailing_comment(line).strip()
            if stripped.startswith(("//", "/*", "*")):
                continue
            for m in EVENT_GLUE_RE.finditer(stripped):
                before = stripped[:m.start()].rstrip()
                if not re.search(r"[A-Za-z0-9_>)\]]$", before):
                    continue  # arrow into a macro/template, not a call
                offenders.append(f"{rel}:{line_no}: {stripped}")
    return offenders


def test_event_glue_goes_through_checked_helpers():
    offenders = event_glue_offenders(REPO)
    assert not offenders, \
        "raw JVMTI event glue — use hp::setup_events / hp::enable_events:\n" \
        + "\n".join(offenders)



# ── hygiene-gate self-tests (synthetic trees) ────────────────────────────────


def _write_source(root, rel, text):
    p = Path(root) / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text, encoding="utf-8")


def test_strip_trailing_comment_cases():
    # // and /* cut only outside string literals; escaped quotes do not end strings.
    assert strip_trailing_comment("int x = 1; // note") == "int x = 1; "
    assert strip_trailing_comment("int x = 1; /* note */ y") == "int x = 1; "
    assert strip_trailing_comment('const char* s = "a//b";') == 'const char* s = "a//b";'
    assert strip_trailing_comment(r'const char* s = "q\" // tail";') \
        == r'const char* s = "q\" // tail";'


def test_symbol_gate_flags_raw_call_site_literal(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'auto* p = find_symbol(SYM_LIBJVM, "__ZN8Universe14_collectedHeapE");\n')
    bad = raw_symbol_offenders(str(tmp_path))
    assert len(bad) == 1 and bad[0].startswith("demo/demo.cpp:1:")


def test_symbol_gate_accepts_named_constant_and_comment(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'HP_MANGLE(SYM_COLLECTED_HEAP, "__ZN8Universe14_collectedHeapE");\n'
                  '/// e.g. "__ZTVTester" shows up in doc comments only\n'
                  'auto* p = find_symbol(SYM_LIBJVM, SYM_COLLECTED_HEAP);  // "__ZTVX" too\n')
    assert raw_symbol_offenders(str(tmp_path)) == []


def test_symbol_gate_multiline_macro_continuation(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'HP_MANGLE(SYM_TTY,\n'
                  '          "_tty");  ///< comment on the continuation line\n'
                  'void* p = SYM_TTY;\n')
    assert raw_symbol_offenders(str(tmp_path)) == []


def test_symbol_gate_allows_ztv_prefix_fragments(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'snprintf(buf, sizeof buf, "__ZTV%s", cls);\n')
    assert raw_symbol_offenders(str(tmp_path)) == []


def test_event_glue_gate_flags_raw_calls(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'jvmti->SetEventCallbacks(&cbs, (jint)sizeof(cbs));\n'
                  'jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH,\n'
                  '                                nullptr);\n')
    bad = event_glue_offenders(str(tmp_path))
    assert len(bad) == 2


def test_event_glue_gate_ignores_comments_field_access_and_helpers(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  '// jvmti->SetEventCallbacks(&cbs, n); appears in the header doc\n'
                  'cbs.VMDeath = nullptr;\n'
                  'hp::setup_events(jvmti, "agent", cbs, {JVMTI_EVENT_VM_DEATH});\n')
    assert event_glue_offenders(str(tmp_path)) == []


def test_event_glue_gate_respects_allowlist_and_skips_build_dirs(tmp_path):
    _write_source(tmp_path, "npe-stub/npe_hijack.cpp", 'jvmti->SetEventCallbacks(&cbs, 0);\n')
    _write_source(tmp_path, "hotpatch/hotpatch_jni.h",
                  'jvmtiError err = jvmti->SetEventCallbacks(&cbs, n);\n'
                  'jvmti->SetEventNotificationMode(JVMTI_ENABLE, e, nullptr);\n')
    _write_source(tmp_path, "agent/build/generated.cpp", 'jvmti->SetEventCallbacks(&cbs, 0);\n')
    assert event_glue_offenders(str(tmp_path)) == []

