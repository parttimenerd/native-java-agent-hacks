"""Build smoke tests for every agent, plus live vtable-slot verification."""
import pytest

from conftest import REPO, lib_ext, run

AGENTS = [
    "gc-toggle",
    "hello-patch",
    "interrupt-suppressor",
    "thread-hider",
    "thread-namer",
    "tty-capture",
    "npe-stub",
    "hotpatch",
    "safepoint-logger",
    "jit-suppressor",
    "math-live",
    "experiments/jit-cost",
    "experiments/osr-detector",
    "experiments/method-call-counter",
    "experiments/handshake-watch",
    "experiments/metaspace-grow-shrink-watch",
    "experiments/allocation-tracker",
    "experiments/heap-watermark-hooks",
    "experiments/instruction-hooks",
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
    import platform
    dylib = f"{REPO}/hotpatch/libhotpatch_test.{lib_ext()}"
    out, code = run([
        "java", f"-agentpath:{dylib}", "-version",
    ])
    assert re.search(r"\d+ slot\(s\) checked, 0 failure\(s\)", out), \
        f"Expected 'N slot(s) checked, 0 failure(s)' in output:\n{out}"
    assert "FAIL" not in out, f"Vtable slot failures:\n{out}"
    # On Linux, vtable symbols aren't exported — the test skips the per-slot check
    linux_skip = platform.system() != "Darwin"
    if not linux_skip:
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
