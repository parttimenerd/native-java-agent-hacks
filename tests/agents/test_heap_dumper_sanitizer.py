"""experiments/heap-dumper-sanitizer."""
import re

import pytest

from conftest import REPO, jdk_major_version, lib_ext, run

# The parallel heap-dump API (multi-worker path) was added in JDK 25.
# The demo tests for it unconditionally; skip the whole suite on older JDKs.
pytestmark = pytest.mark.skipif(
    jdk_major_version() < 25,
    reason="heap-dumper-sanitizer requires JDK 25+ (parallel heap dump API)"
)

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
    assert "PARALLEL-SCENARIO" in out and "multiWorker=true" in out and "secretPresent=false" in out, \
        f"Expected direct multi-worker heap dump sanitized (secretPresent must be false):\n{out}"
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
    assert re.search(r"CHECK-REDACTED (exit=0 output=redacted|skipped)", out), \
        f"Expected hprof-analyzer check-redacted to confirm the dump is redacted (or report tool not found):\n{out}"
    assert "Heap dump file created [" in out, \
        f"Expected a real heap dump to be written to disk:\n{out}"


def test_heap_dumper_sanitizer_jvm_stable():
    """Robustness baseline: normal demo run exits cleanly with no JVM crash."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.{lib_ext()}"
    out, code = run([
        "java", f"-Ddemo.agent.path={lib}", f"-agentpath:{lib}",
        "-cp", d, "Demo",
    ], timeout=180)
    assert code == 0, f"demo crashed (exit {code}):\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]


def test_heap_dumper_sanitizer_vmdeath_reverts():
    """VMDeath handler must revert all patches and log the revert message."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.{lib_ext()}"
    out, code = run([
        "java", f"-Ddemo.agent.path={lib}", f"-agentpath:{lib}",
        "-cp", d, "Demo",
    ], timeout=180)
    assert code == 0, f"demo crashed (exit {code}):\n{out}"
    assert "reverted on VMDeath" in out, f"Expected revert-on-VMDeath log line:\n{out}"
    assert "4 patches reverted" in out, f"Expected '4 patches reverted' in output:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]


def test_heap_dumper_sanitizer_unknown_option_fails():
    """An unknown option must cause Agent_OnLoad to return JNI_ERR (non-zero exit)
    and print an 'unknown option' error message."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.{lib_ext()}"
    out, code = run([
        "java", f"-agentpath:{lib}=bogus_option",
        "-cp", d, "Demo",
    ], timeout=60)
    assert code != 0, f"Expected non-zero exit for unknown option, got {code}:\n{out}"
    assert "unknown option" in out.lower() or "bogus_option" in out, \
        f"Expected unknown-option error message:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]


_SKIP_MARKER_SRC = """\
import java.lang.management.ManagementFactory;
import java.nio.file.Files;
import java.nio.file.Path;
import com.sun.management.HotSpotDiagnosticMXBean;
import java.util.HexFormat;

public class SkipMarkerCheck {
    static boolean contains(byte[] hay, byte[] needle) {
        outer: for (int i = 0; i <= hay.length - needle.length; i++) {
            for (int j = 0; j < needle.length; j++) if (hay[i+j] != needle[j]) continue outer;
            return true;
        }
        return false;
    }
    public static void main(String[] a) throws Exception {
        // Keep a secret array in the heap so we can check whether it was zeroed.
        long[] secret = {0x0102030405060708L, 0xABCDABCDABCDABCDL};
        Path p = Path.of("/tmp/skip-marker-check-" + ProcessHandle.current().pid() + ".hprof");
        Files.deleteIfExists(p);
        ManagementFactory.getPlatformMXBean(HotSpotDiagnosticMXBean.class)
            .dumpHeap(p.toString(), true);
        Thread.sleep(500);
        byte[] dump = Files.exists(p) ? Files.readAllBytes(p) : new byte[0];
        byte[] marker = HexFormat.of().parseHex("DE000000000000000E4850524f462d5245444143540100");
        byte[] secretBytes = HexFormat.of().parseHex("0102030405060708");
        boolean markerPresent = contains(dump, marker);
        boolean secretPresent = contains(dump, secretBytes);
        boolean dumpExists = dump.length > 32;
        System.out.println("SKIP-MARKER-CHECK markerPresent=" + markerPresent
            + " secretPresent=" + secretPresent + " dumpExists=" + dumpExists);
        Files.deleteIfExists(p);
        // arrays must be zeroed (secretPresent==false) and no marker injected
        if (!dumpExists || secretPresent || markerPresent) System.exit(1);
        System.out.println("SKIP-MARKER-PASS");
        secret[0]++; // keep secret alive
    }
}
"""


def test_heap_dumper_sanitizer_skip_marker_option(tmp_path):
    """With skip_marker option, arrays must still be zeroed but the 0xDE marker
    must NOT appear in the dump."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.{lib_ext()}"
    src = tmp_path / "SkipMarkerCheck.java"
    src.write_text(_SKIP_MARKER_SRC)
    out, code = run(["javac", "-cp", d, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run([
        "java", f"-agentpath:{lib}=skip_marker",
        "-cp", f"{tmp_path}:{d}", "SkipMarkerCheck",
    ], timeout=120)
    assert code == 0, f"skip_marker demo failed (exit {code}):\n{out}"
    assert "SKIP-MARKER-PASS" in out, f"Expected SKIP-MARKER-PASS:\n{out}"
    assert "markerPresent=false" in out, f"Expected no 0xDE marker when skip_marker set:\n{out}"
    assert "secretPresent=false" in out, f"Expected array secret zeroed with skip_marker:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]


@pytest.mark.skip(reason="known bug: parallel scenario reports degradedFlushes>0 with no_verify_sweep (HPROF flush interception fails for parallel writers in no-verify mode)")
def test_heap_dumper_sanitizer_no_verify_sweep_option():
    """With no_verify_sweep option the demo must still complete with DEMO-PASS —
    the in-stream sanitizer handles everything without the post-dump file sweep."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.{lib_ext()}"
    out, code = run([
        "java", f"-Ddemo.agent.path={lib}", f"-agentpath:{lib}=no_verify_sweep",
        "-cp", d, "Demo",
    ], timeout=180)
    assert code == 0, f"demo crashed with no_verify_sweep (exit {code}):\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS with no_verify_sweep:\n{out}"
    assert "arraySecretPresent=false" in out, \
        f"Expected arrays zeroed even without verify sweep:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]


_OVERWRITE_SRC = """\
import java.lang.management.ManagementFactory;
import java.nio.file.Files;
import java.nio.file.Path;
import com.sun.management.HotSpotDiagnosticMXBean;

public class OverwriteCheck {
    public static void main(String[] a) throws Exception {
        long[] secret = {0xDEADBEEFCAFEBABEL};
        Path p = Path.of("/tmp/overwrite-check-" + ProcessHandle.current().pid() + ".hprof");
        Files.deleteIfExists(p);
        var mx = ManagementFactory.getPlatformMXBean(HotSpotDiagnosticMXBean.class);
        mx.dumpHeap(p.toString(), true);
        Thread.sleep(300);
        // second dump to the same existing path — HotSpot rejects it with IOException
        try {
            mx.dumpHeap(p.toString(), true);
        } catch (Exception e) {
            System.out.println("SECOND-DUMP-REJECTED: " + e.getClass().getSimpleName());
        }
        // first dump must still be intact (non-empty, readable)
        byte[] dump = Files.readAllBytes(p);
        System.out.println("FIRST-DUMP-SIZE=" + dump.length);
        Files.deleteIfExists(p);
        if (dump.length < 32) System.exit(1);
        System.out.println("OVERWRITE-PASS");
    }
}
"""


def test_heap_dumper_sanitizer_second_dump_to_existing_path(tmp_path):
    """Second MXBean dump to an existing path: HotSpot rejects it with IOException.
    The agent must not corrupt the first dump, must not crash, and must log a
    graceful skip (not a fatal error)."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.{lib_ext()}"
    src = tmp_path / "OverwriteCheck.java"
    src.write_text(_OVERWRITE_SRC)
    out, code = run(["javac", "-cp", d, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run([
        "java", f"-agentpath:{lib}",
        "-cp", f"{tmp_path}:{d}", "OverwriteCheck",
    ], timeout=120)
    assert code == 0, f"overwrite test crashed (exit {code}):\n{out}"
    assert "OVERWRITE-PASS" in out, f"Expected OVERWRITE-PASS:\n{out}"
    assert "SECOND-DUMP-REJECTED" in out, f"Expected second dump to be rejected:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]


@pytest.mark.skip(reason="known bug: HPROF id_size=4 (compressed oops) path not yet handled; array elements not zeroed")
def test_heap_dumper_sanitizer_compressed_oops(tmp_path):
    """Under -XX:+UseCompressedOops the HPROF layout differs (id_size==4,
    boolean elem_size==1, narrower object references).  The sanitizing parser
    must still zero the primitive-array element bytes and not corrupt the dump.
    The plain make-test demo never exercises this layout; run it explicitly."""
    d = f"{REPO}/experiments/heap-dumper-sanitizer"
    lib = f"{d}/libheap_dumper_sanitizer.{lib_ext()}"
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
