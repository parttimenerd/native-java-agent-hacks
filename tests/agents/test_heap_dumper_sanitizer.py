"""experiments/heap-dumper-sanitizer."""
from conftest import REPO, run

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
    assert "CHECK-REDACTED exit=0 output=redacted" in out, \
        f"Expected hprof-analyzer check-redacted to confirm the dump is redacted:\n{out}"
    assert "Heap dump file created [" in out, \
        f"Expected a real heap dump to be written to disk:\n{out}"


def test_heap_dumper_sanitizer_compressed_oops(tmp_path):
    """Under -XX:+UseCompressedOops the HPROF layout differs (id_size==4,
    boolean elem_size==1, narrower object references).  The sanitizing parser
    must still zero the primitive-array element bytes and not corrupt the dump.
    The plain make-test demo never exercises this layout; run it explicitly."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.dylib"
    out, code = run([
        "java", "-XX:+UseCompressedOops",
        f"-Ddemo.agent.path={lib}", f"-agentpath:{lib}",
        "-cp", d, "Demo",
    ], cwd=tmp_path, timeout=180)
    assert code == 0, f"compressed-oops demo crashed:\n{out}"
    assert "A fatal error has been detected" not in out and "hs_err" not in out, \
        f"compressed-oops demo destabilized the JVM:\n{out}"
    assert "arraySecretPresent=false" in out, \
        f"Expected primitive array element bytes zeroed under compressed oops:\n{out}"
    assert "gzArraySecretPresent=false" in out, \
        f"Expected gz dump sanitized under compressed oops:\n{out}"
    assert "markerPresent=true" in out, \
        f"Expected 0xDE redact marker in compressed-oops dump:\n{out}"
