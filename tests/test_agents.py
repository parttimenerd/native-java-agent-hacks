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
    "gc-disabler",
    "hotpatch",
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
    assert "allocation_tracker statistics:" in out, f"Missing stats dump:\n{out}"
    assert "PASS: allocation-tracker demo completed" in out, out


def test_output_capturer_counts_writes():
    out, code = _run_agent_demo("output-capturer", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "output_capturer: loaded" in out, f"Missing load log:\n{out}"
    assert re.search(r"output_capturer: \d+ write calls, \d+ bytes total", out), \
        f"Missing write counters:\n{out}"
    assert "PASS: output-capturer demo completed" in out, out


def test_thread_activity_logger_tracks_lifecycle():
    out, code = _run_agent_demo("thread-activity-logger", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "loaded and tracking thread lifecycle" in out, f"Missing load log:\n{out}"
    assert re.search(r"thread_activity_logger: thread started '", out), \
        f"Expected at least one thread-start log:\n{out}"
    assert "PASS: thread-activity-logger demo completed" in out, out


def test_vm_operation_logger_logs_histogram():
    out, code = _run_agent_demo("vm-operation-logger", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "patched VM_Operation::name()" in out, f"Missing patch log:\n{out}"
    assert "VM operations executed" in out, f"Missing op count:\n{out}"
    assert "breakdown by type:" in out, f"Missing histogram:\n{out}"
    assert "PASS: vm-operation-logger demo completed" in out, out


def test_explicit_gc_rate_limiter_blocks_rapid_jcmds():
    """Demo fires several `jcmd GC.run` within the cooldown — some must be blocked."""
    out, code = _run_agent_demo("experiments/explicit-gc-rate-limiter", "Demo",
                          agent_opts="=cooldown_ms=4000", timeout=120)
    assert code == 0, f"demo exited {code}:\n{out}"
    m = re.search(r"RATE-LIMITER allowed=(\d+) blocked=(\d+)", out)
    assert m, f"Missing RATE-LIMITER summary:\n{out}"
    assert int(m.group(1)) >= 1, f"Expected at least one allowed GC:\n{out}"
    assert int(m.group(2)) >= 1, f"Expected at least one blocked GC:\n{out}"
    assert re.search(r"patch reverted on VMDeath \(allowed=\d+ blocked=\d+\)", out), \
        f"Missing VMDeath revert log:\n{out}"


def test_heap_dump_hijack_suppresses_real_dump():
    out, code = _run_agent_demo("experiments/heap-dump-hijack", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "HeapDumpDCmd::execute patched" in out, f"Missing patch log:\n{out}"
    assert re.search(r"intercepted GC\.heap_dump request #\d+", out), \
        f"Expected at least one interception:\n{out}"
    assert "wrote fake HPROF header" in out, f"Fake dump not written:\n{out}"
    assert re.search(r"\d+ dump\(s\) intercepted; patch reverted", out), \
        f"Missing VMDeath summary:\n{out}"
    assert "Demo done." in out, out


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


def test_capacity_monitor_samples_capacity():
    out, code = _run_agent_demo("capacity-monitor", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "capacity_monitor: patched G1CollectedHeap::capacity()" in out, \
        f"Missing patch log:\n{out}"
    m = re.search(r"cleanup complete \((\d+) capacity queries", out)
    assert m and int(m.group(1)) >= 1, f"Missing query counter:\n{out}"
    assert re.search(r"last capacity=[1-9]\d*", out), f"Missing final capacity:\n{out}"


def _run_watermark_cmd(opts, timeout=120):
    d = "experiments/heap-watermark-cmd"
    return run([
        "java",
        f"-agentpath:{REPO}/{d}/libheap_watermark_cmd.{lib_ext()}={opts}",
        "-XX:+UseG1GC", "-Xmx64m",
        "-cp", f"{REPO}/{d}", "Demo",
    ], timeout=timeout)


def test_heap_watermark_cmd_fires_command():
    """watermark=40 under -Xmx64m: command must execute and echo ALERT."""
    out, code = _run_watermark_cmd(
        "watermark=40,verbose,cooldown=5,cmd=echo ALERT: heap at %u%% used pid=%p")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(r"patched \d+ vtables", out), f"Missing patch count:\n{out}"
    assert "FIRING #1" in out, f"Watermark never fired:\n{out}"
    assert "running: echo ALERT" in out, f"Command not launched:\n{out}"
    m = re.search(r"ALERT: heap at (\d+)% used pid=(\d+)", out)
    assert m and int(m.group(1)) > 0 and int(m.group(2)) > 0, \
        f"Expected substituted 'ALERT: heap at N% used pid=P' (%% must collapse to %):\n{out}"
    assert "Demo done." in out, out


def test_heap_watermark_cmd_fullgc_path():
    """watermark=1,fullgc=1: full-GC decision path must be exercised."""
    out, code = _run_watermark_cmd(
        "watermark=1,fullgc=1,cooldown=5,verbose,"
        "cmd=echo ALERT: still high after full GC: %u%%")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "after full GC:" in out, f"fullgc decision path not exercised:\n{out}"
    assert "FIRING #1" in out, f"Watermark never fired:\n{out}"
    assert "ALERT: still high" in out, f"Command output missing:\n{out}"
    assert "Demo done." in out, out
