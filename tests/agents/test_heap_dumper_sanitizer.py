"""experiments/heap-dumper-sanitizer.

Two layers:

* `make test` runs Demo.java, which exercises every scenario in one JVM
  (plain / gz / MXBean / parallel / overlapping requests / fail-closed).
* The end-to-end tests below follow the README workflows with SecretApp.java
  (an app holding a password String, a char[] PIN, a byte[] key, a long[] of
  account numbers and an object with scalar fields): start it with the agent,
  take a dump the documented way, then parse the *whole* file with the
  independent checker verify_hprof.py. A dump passes only if it is
  structurally valid HPROF (every record parses, HEAP_DUMP_END at EOF), every
  primitive array is all-zero, none of the secrets occur anywhere in the file
  (Latin-1/UTF-8/UTF-16 searched), and the scalar fields are still intact
  (documented policy: they are not redacted). A control run without the agent
  proves the same checks do see the secrets.

All dumps go to pytest's tmp_path and are deleted after parsing; heaps are
small (<= 256 MiB).
"""
import functools
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess

import pytest

from conftest import REPO, agent, agent_cp, assert_no_crash, jdk_major_version, run

HDS = "experiments/heap-dumper-sanitizer"
HDS_DIR = f"{REPO}/{HDS}"

# The parallel heap-dump path (-parallel=N) and the Demo scenarios need JDK 25+.
pytestmark = pytest.mark.skipif(
    jdk_major_version() < 25,
    reason="heap-dumper-sanitizer is verified on JDK 25+ (parallel heap dump API)")


def _load_verifier():
    spec = importlib.util.spec_from_file_location("verify_hprof", f"{HDS_DIR}/verify_hprof.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


verify_hprof = _load_verifier()


def lib():
    return agent(HDS)


@pytest.fixture(scope="module", autouse=True)
def _built():
    out, code = run(["make", "-C", HDS_DIR, "all"], timeout=300)
    assert code == 0, f"build failed:\n{out}"


# ── make test (Demo.java scenario suite) ─────────────────────────────────────


@functools.lru_cache(maxsize=1)
def _make_test():
    return run(["make", "-C", HDS_DIR, "test"], timeout=300)


def test_scanner_unit_test():
    """The HPROF stream walker, fed a synthetic stream with every record type
    cut at every slice size, zeroes exactly the prim-array element bytes."""
    out, code = run(["make", "-C", HDS_DIR, "unit-test"], timeout=120)
    assert code == 0 and "hprof_scanner_test: OK" in out, out


def test_heap_dumper_sanitizer():
    out, code = _make_test()
    assert code == 0, f"heap-dumper-sanitizer demo failed:\n{out}"
    for marker in ["DEMO-PASS", "GZ-DEMO-PASS", "MXBEAN-DEMO-PASS", "OVERLAP-PASS",
                   "MIXED-OVERLAP-PASS", "PARALLEL-DEMO-PASS", "FAIL-CLOSED-PASS",
                   "MXBEAN-FAIL-CLOSED-PASS", "PASS: heap-dumper-sanitizer"]:
        assert marker in out, f"Expected {marker}:\n{out}"
    assert "PARALLEL-SCENARIO" in out and "multiWorker=true" in out \
        and "secretPresent=false" in out, out
    assert "requestedExists=false requestedSize=-1 blockedRequests=1 zeroedArrays=0 " \
           "zeroedBytes=0" in out, "forced flush-patch failure must refuse before the file " \
                                   f"reaches disk:\n{out}"
    assert "[hotpatch] heap-dumper-sanitizer: patched VM_HeapDumper::doit" in out, out
    assert "counterScopeLooksRight=true" in out, out
    assert "injected 0xDE redact marker" in out, out
    assert re.search(r"CHECK-REDACTED (exit=0 output=redacted|skipped)", out), out


def test_heap_dumper_sanitizer_reverts_on_vmdeath():
    """AGENTS.md rule 6: every patch is reverted at VMDeath."""
    out, code = _make_test()
    assert code == 0, out
    assert "reverted on VMDeath" in out, out
    assert "4 patches reverted" in out, out
    assert "A fatal error has been detected" not in out and "hs_err" not in out, out


# ── option handling ──────────────────────────────────────────────────────────


@pytest.mark.parametrize("opts", ["bogus_option", "skip_marker,typo", "no_verify_sweep"])
def test_unknown_option_fails_with_actionable_message(opts):
    """Unknown options abort startup and name the valid ones."""
    out, code = run(["java", f"-agentpath:{lib()}={opts}", "-version"], timeout=60)
    assert code != 0, f"expected startup failure for '{opts}':\n{out}"
    assert "unknown option" in out and "valid, comma-separated: skip_marker" in out, out
    assert "A fatal error has been detected" not in out, out


# ── end-to-end workflows (SecretApp + verify_hprof.py) ───────────────────────


class SecretApp:
    """`java [-agentpath] SecretApp <mode>` with the README's workflow helpers."""

    def __init__(self, tmp_path, agent_opts=None, mode=("wait",), jvm=(), env=None,
                 prefix=()):
        cmd = [*prefix, "java", "-Xmx256m", *jvm]
        if agent_opts is not None:
            cmd.append(f"-agentpath:{lib()}" + (f"={agent_opts}" if agent_opts else ""))
        cmd += ["-cp", agent_cp(HDS), "SecretApp", *mode]
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, text=True, cwd=tmp_path,
                                     env=env)
        self.lines = []
        for line in self.proc.stdout:
            self.lines.append(line)
            if line.startswith("READY"):
                break
        else:
            raise AssertionError("SecretApp exited early:\n" + "".join(self.lines))
        self.secrets = _parse_secrets("".join(self.lines))

    def jcmd(self, *args, timeout=120):
        return run(["jcmd", str(self.proc.pid), *args], timeout=timeout)

    def stop(self):
        self.proc.stdin.close()
        rest = self.proc.stdout.read()
        self.proc.wait(timeout=60)
        return "".join(self.lines) + rest, self.proc.returncode


def _parse_secrets(out):
    m = re.search(r"SECRETS password=(\S+) owner=(\S+) pin=(\S+) key=(\S+) account=(\S+)", out)
    assert m, f"SecretApp did not print its secrets:\n{out}"
    return {"password": m.group(1), "owner": m.group(2), "pin": m.group(3),
            "key": bytes.fromhex(m.group(4)),
            "account": int(m.group(5), 16).to_bytes(8, "big")}


def _secret_hits(path, secrets):
    """Which secrets occur anywhere in the (decompressed) dump."""
    data, _ = verify_hprof.read_dump(path)
    hits = {}
    for name in ("password", "owner", "pin"):
        s = secrets[name]
        hits[name] = any(e in data for e in (s.encode("latin-1"), s.encode("utf-16-be"),
                                             s.encode("utf-16-le")))
    hits["key"] = secrets["key"] in data
    hits["account"] = secrets["account"] in data
    return hits


def assert_sanitized(path, secrets, marker=True):
    """The documented guarantees for a dump written with the agent."""
    assert os.path.exists(path), f"dump not written: {path}"
    report = verify_hprof.parse_hprof(path, keep_instances_of=["SecretApp$Account"])
    assert report.end_record_at_eof, "dump is not structurally complete HPROF"
    assert report.prim_arrays > 1000, report.as_dict()
    assert report.dirty_prim_arrays == 0, \
        f"{report.dirty_prim_arrays} primitive arrays still hold data: {report.dirty_by_type}"
    leaked = [k for k, hit in _secret_hits(path, secrets).items() if hit]
    assert not leaked, f"secrets still present in the dump: {leaked}"
    assert report.marker_present == marker, f"0xDE marker present={report.marker_present}"
    accounts = report.instance_fields("SecretApp$Account")
    assert len(accounts) == 1, accounts
    # Policy: scalar fields are NOT redacted; references and the graph survive.
    assert accounts[0]["pin"] == 424242 and accounts[0]["token"] == 0x1122334455667788, accounts
    assert accounts[0]["balance"] == 1234.5 and accounts[0]["key"] != 0, accounts
    os.remove(path)


def test_control_without_agent_dump_contains_secrets(tmp_path):
    """Sanity check for the checks below: without the agent the same dump
    holds every secret and thousands of non-zero arrays."""
    app = SecretApp(tmp_path, agent_opts=None)
    dump = tmp_path / "plain.hprof"
    out, code = app.jcmd("GC.heap_dump", str(dump))
    app.stop()
    assert code == 0, out
    report = verify_hprof.parse_hprof(str(dump))
    assert report.end_record_at_eof and report.dirty_prim_arrays > 1000, report.as_dict()
    assert all(_secret_hits(str(dump), app.secrets).values()), _secret_hits(str(dump), app.secrets)
    assert not report.marker_present
    os.remove(dump)


@pytest.mark.parametrize("jcmd_args,name", [
    ([], "plain.hprof"),
    (["-gz=1"], "compressed.hprof.gz"),
    (["-parallel=4"], "parallel.hprof"),
    (["-all"], "all-objects.hprof"),
], ids=["plain", "gz", "parallel", "all-objects"])
def test_jcmd_gc_heap_dump_is_sanitized(tmp_path, jcmd_args, name):
    """README walkthrough: -agentpath at startup, then jcmd GC.heap_dump."""
    mode = ("fill", "64", "wait") if "-parallel=4" in jcmd_args else ("wait",)
    app = SecretApp(tmp_path, agent_opts="", mode=mode)
    dump = tmp_path / name
    out, code = app.jcmd("GC.heap_dump", *jcmd_args, str(dump))
    log, rc = app.stop()
    assert code == 0 and "Heap dump file created" in out, out
    assert "degradedFlushes=0" in log, f"a dump writer could not be tracked:\n{log}"
    assert_sanitized(str(dump), app.secrets)
    assert_no_crash(log, rc, "SecretApp")


def test_parallel_dumps_repeatedly_stay_valid(tmp_path):
    """Regression: parallel dump workers are allocated back to back; the
    layout scan once mistook a neighbour writer's buffer for its own (and
    skipped a worker's first flush), producing a corrupt, partly unsanitized
    dump on roughly every third run."""
    app = SecretApp(tmp_path, agent_opts="", mode=("fill", "64", "wait"))
    try:
        for i in range(4):
            dump = tmp_path / f"parallel-{i}.hprof"
            out, code = app.jcmd("GC.heap_dump", "-parallel=4", str(dump))
            assert code == 0 and "Heap dump file created" in out, out
            assert_sanitized(str(dump), app.secrets)
    finally:
        log, _ = app.stop()
    assert log.count("degradedFlushes=0") == 4, log
    assert re.search(r"writers=[2-9]", log), f"expected a multi-writer dump:\n{log}"


@pytest.mark.skipif(shutil.which("taskset") is None, reason="needs Linux taskset")
def test_parallel_dumps_on_two_cpus_track_every_worker(tmp_path):
    """Regression: a worker DumpWriter's freshly malloc'd buffer can be mapped
    but not yet touched (first flush empty, tail never written).  The layout
    scan's readability probe used /proc/self/pagemap 'present' bits and so
    reported "no output buffer found", zeroing the whole stream (intermittent
    on 4-vCPU CI runners).  MALLOC_MMAP_THRESHOLD_ makes glibc hand out fresh,
    untouched mmap'd buffers every time, so the old bug reproduces
    deterministically (3/3) instead of depending on heap layout."""
    env = dict(os.environ, MALLOC_MMAP_THRESHOLD_="65536")
    app = SecretApp(tmp_path, agent_opts="", mode=("fill", "64", "wait"),
                    prefix=("taskset", "-c", "0-1"), env=env)
    try:
        for i in range(6):
            dump = tmp_path / f"cpu2-{i}.hprof"
            out, code = app.jcmd("GC.heap_dump", "-parallel=4", str(dump))
            assert code == 0 and "Heap dump file created" in out, out
            assert_sanitized(str(dump), app.secrets)
    finally:
        log, _ = app.stop()
    assert "no output buffer found" not in log, log
    assert log.count("degradedFlushes=0") == 6, log


def _assert_nothing_leaks(path, secrets):
    """A dump whose writers could not be tracked: it may be unusable, but no
    primitive-array byte or secret may be in it."""
    if not os.path.exists(path) or os.path.getsize(path) == 0:
        return  # refused / truncated
    try:
        report = verify_hprof.parse_hprof(path)
        assert report.dirty_prim_arrays == 0, report.dirty_by_type
    except verify_hprof.HprofError:
        pass  # structurally broken is fine; leaking is not
    try:
        data, _ = verify_hprof.read_dump(path)
    except Exception:  # corrupt gzip: fall back to the raw bytes
        with open(path, "rb") as f:
            data = f.read()
    for name in ("password", "owner", "pin"):
        s = secrets[name]
        assert not any(e in data for e in (s.encode("latin-1"), s.encode("utf-16-be"),
                                           s.encode("utf-16-le"))), f"{name} leaked"
    assert secrets["key"] not in data and secrets["account"] not in data
    os.remove(path)


@pytest.mark.parametrize("force", ["1", "2"])
@pytest.mark.parametrize("jcmd_args", [[], ["-gz=1"], ["-parallel=4"], ["-gz=1", "-parallel=4"]],
                         ids=["plain", "gz", "parallel", "gz-parallel"])
def test_unknown_writer_layout_never_leaks(tmp_path, jcmd_args, force):
    """Fail-closed fallback.  HEAP_DUMPER_SANITIZER_TEST_FORCE_UNKNOWN_LAYOUT
    makes buffer discovery fail for every DumpWriter (1) or for every writer
    after the first one found (2).  Regression: a writer whose buffer was never
    located was 'zeroed' through an unset offset, i.e. not at all, so its
    primitive arrays reached the file."""
    env = dict(os.environ, HEAP_DUMPER_SANITIZER_TEST_FORCE_UNKNOWN_LAYOUT=force)
    app = SecretApp(tmp_path, agent_opts="", mode=("fill", "64", "wait"), env=env)
    dump = tmp_path / "unknown.hprof"
    try:
        app.jcmd("GC.heap_dump", *jcmd_args, str(dump))
    finally:
        log, _ = app.stop()
    assert "forced to fail" in log or force == "2", log
    _assert_nothing_leaks(str(dump), app.secrets)


def test_mxbean_dump_is_sanitized(tmp_path):
    """HotSpotDiagnosticMXBean.dumpHeap() from inside the application."""
    dump = tmp_path / "mxbean.hprof"
    out, code = run(["java", "-Xmx128m", f"-agentpath:{lib()}", "-cp", agent_cp(HDS),
                     "SecretApp", "mxbean", str(dump)], timeout=120)
    assert code == 0 and "MXBEAN-DUMPED" in out, out
    assert_sanitized(str(dump), _parse_secrets(out))


def test_heap_dump_on_out_of_memory_is_sanitized(tmp_path):
    """-XX:+HeapDumpOnOutOfMemoryError goes through VM_HeapDumper::doit only
    (a 'deferred' session finished by the HEAP_DUMP_END flush)."""
    dump = tmp_path / "oom.hprof"
    out, code = run(["java", "-Xmx48m", "-XX:+HeapDumpOnOutOfMemoryError",
                     f"-XX:HeapDumpPath={dump}", f"-agentpath:{lib()}", "-cp", agent_cp(HDS),
                     "SecretApp", "oom"], timeout=120)
    assert code == 0 and "OOM-DONE" in out and "Heap dump file created" in out, out
    assert_sanitized(str(dump), _parse_secrets(out))


def test_jmap_dump_is_sanitized(tmp_path):
    """jmap -dump uses the attach 'dumpheap' command, not the GC.heap_dump dcmd."""
    if not shutil.which("jmap"):
        pytest.skip("jmap not on PATH")
    app = SecretApp(tmp_path, agent_opts="")
    dump = tmp_path / "jmap.hprof"
    out, code = run(["jmap", f"-dump:format=b,file={dump}", str(app.proc.pid)], timeout=120)
    log, rc = app.stop()
    assert code == 0 and "Heap dump file created" in out, out
    assert_sanitized(str(dump), app.secrets)
    assert_no_crash(log, rc, "SecretApp")


def test_dynamic_attach_then_dump_is_sanitized(tmp_path):
    """jcmd <pid> JVMTI.agent_load <lib> attaches to a running JVM; dumps
    taken afterwards are sanitized."""
    app = SecretApp(tmp_path, agent_opts=None, jvm=("-XX:+EnableDynamicAgentLoading",))
    out, code = app.jcmd("JVMTI.agent_load", lib(), "")
    assert code == 0 and "return code: 0" in out, out
    dump = tmp_path / "attached.hprof"
    out, code = app.jcmd("GC.heap_dump", str(dump))
    log, rc = app.stop()
    assert code == 0 and "Heap dump file created" in out, out
    assert "sanitizer active (attached)" in log, log
    assert_sanitized(str(dump), app.secrets)


def test_skip_marker_option(tmp_path):
    """skip_marker: arrays still zeroed, but no 0xDE record."""
    app = SecretApp(tmp_path, agent_opts="skip_marker")
    dump = tmp_path / "nomarker.hprof"
    out, code = app.jcmd("GC.heap_dump", str(dump))
    app.stop()
    assert code == 0, out
    assert_sanitized(str(dump), app.secrets, marker=False)


@pytest.mark.parametrize("flag", ["-XX:NativeMemoryTracking=summary", "-XX:-UseCompressedOops"],
                         ids=["nmt", "no-compressed-oops"])
def test_sanitized_under_jvm_flags(tmp_path, flag):
    """NMT prepends a header to every os::malloc block (so the writer buffer
    is no longer a plain malloc pointer); uncompressed oops change the heap
    layout.  Neither may defeat the sanitizer."""
    app = SecretApp(tmp_path, agent_opts="", jvm=(flag,))
    dump = tmp_path / "flagged.hprof"
    out, code = app.jcmd("GC.heap_dump", str(dump))
    log, _ = app.stop()
    assert code == 0, out
    assert "degradedFlushes=0" in log, log
    assert_sanitized(str(dump), app.secrets)


# ── fail closed, and never touch a file after the fact ───────────────────────


def _fail_patch_env():
    env = dict(os.environ)
    env["HEAP_DUMPER_SANITIZER_TEST_FAIL_FLUSH_PATCH"] = "1"
    return env


def test_fail_closed_jcmd_creates_no_file(tmp_path):
    """If the flush hook cannot be installed the jcmd dump is refused before
    HotSpot creates the file; the reason is logged on the target's stderr."""
    app = SecretApp(tmp_path, agent_opts="", env=_fail_patch_env())
    dump = tmp_path / "refused.hprof"
    out, code = app.jcmd("GC.heap_dump", str(dump))
    log, rc = app.stop()
    assert not dump.exists(), f"refused dump left a file behind:\n{out}"
    assert "refusing heap dump because DumpWriter::flush could not be sanitized" in log, log
    assert_no_crash(log, rc, "SecretApp")


def test_fail_closed_mxbean_throws_ioexception(tmp_path):
    dump = tmp_path / "refused.hprof"
    out, code = run(["java", "-Xmx128m", f"-agentpath:{lib()}", "-cp", agent_cp(HDS),
                     "SecretApp", "mxbean", str(dump)], timeout=120, env=_fail_patch_env())
    assert code == 0, out
    assert "MXBEAN-REFUSED java.io.IOException: heap-dumper-sanitizer refused heap dump " \
           "because DumpWriter::flush could not be sanitized" in out, out
    assert not dump.exists()


def test_existing_file_is_never_modified(tmp_path):
    """The agent sanitizes on the fly only: a dump HotSpot refuses because the
    target file exists must leave that file byte-for-byte untouched (an
    earlier version re-opened the path after the dump and 'repaired' it)."""
    control = SecretApp(tmp_path, agent_opts=None)
    victim = tmp_path / "existing.hprof"
    out, code = control.jcmd("GC.heap_dump", str(victim))
    control.stop()
    assert code == 0, out
    before = hashlib.sha256(victim.read_bytes()).hexdigest()

    app = SecretApp(tmp_path, agent_opts="")
    out, _ = app.jcmd("GC.heap_dump", str(victim))
    log, rc = app.stop()
    assert "Heap dump file created" not in out, f"HotSpot overwrote the file?\n{out}"
    assert hashlib.sha256(victim.read_bytes()).hexdigest() == before, \
        "the agent modified a pre-existing file"
    assert_no_crash(log, rc, "SecretApp")
    os.remove(victim)


def test_second_mxbean_dump_to_existing_path(tmp_path):
    """HotSpot rejects a second dump to an existing path with IOException; the
    first dump stays valid and sanitized and the JVM keeps running."""
    dump = tmp_path / "twice.hprof"
    src = tmp_path / "Twice.java"
    src.write_text("""
import com.sun.management.HotSpotDiagnosticMXBean;
import java.lang.management.ManagementFactory;
public class Twice {
    public static void main(String[] a) throws Exception {
        SecretApp.initSecrets();
        var mx = ManagementFactory.getPlatformMXBean(HotSpotDiagnosticMXBean.class);
        mx.dumpHeap(a[0], true);
        try { mx.dumpHeap(a[0], true); System.out.println("SECOND-DUMP-ACCEPTED"); }
        catch (java.io.IOException e) { System.out.println("SECOND-DUMP-REJECTED " + e); }
        mx.dumpHeap(a[0].replace(".hprof", "-third.hprof"), true); // sessions not wedged
        System.out.println("THIRD-DUMP-OK");
    }
}
""")
    out, code = run(["javac", "-cp", agent_cp(HDS), "-d", str(tmp_path), str(src)])
    assert code == 0, out
    out, code = run(["java", "-Xmx128m", f"-agentpath:{lib()}",
                     "-cp", f"{tmp_path}{os.pathsep}{agent_cp(HDS)}", "Twice", str(dump)],
                    timeout=120)
    assert_no_crash(out, code, "Twice")
    assert "SECOND-DUMP-REJECTED" in out and "THIRD-DUMP-OK" in out, out
    secrets = _parse_secrets(out)
    assert_sanitized(str(dump), secrets)
    assert_sanitized(str(tmp_path / "twice-third.hprof"), secrets)
