"""experiments/fork-heap-dumper — every heap dump is written by a fork()ed copy
of the JVM.

One Demo run per module: an MXBean dump (live=true), a jcmd -gz=1 -parallel=4
dump, a jcmd -all dump and a jmap dump with the agent loaded.  The -all dump is kept and
parsed with verify_hprof.py.
"""
import re
import subprocess
import sys

import pytest

from conftest import REPO, agent, agent_cp, assert_no_crash, run

_D = "experiments/fork-heap-dumper"


@pytest.fixture(scope="module")
def demo(tmp_path_factory):
    keep = tmp_path_factory.mktemp("fhd") / "kept.hprof"
    out, code = run(["java", f"-agentpath:{agent(_D)}", "-Xmx1g", f"-Ddemo.keep={keep}",
                     "-cp", agent_cp(_D), "Demo"], timeout=300)
    assert_no_crash(out, code, "fork-heap-dumper demo")
    return out, code, keep


def test_demo_passes(demo):
    out, code, _ = demo
    assert code == 0 and "FORK-DUMP-PASS" in out, out


@pytest.mark.parametrize("label", ["MXBEAN", "JCMD-GZ", "JCMD-ALL", "JMAP"])
def test_each_dump_is_complete(demo, label):
    out, _, _ = demo
    assert re.search(rf"^{label} stall_ms=[\d.,]+ bytes=[1-9]\d* header=true end=true "
                     r"marker=true noLeftovers=true$", out, re.M), out


def test_each_dump_was_forked(demo):
    out, _, _ = demo
    done = re.findall(r"fork-heap-dumper: complete path=\S+ bytes=(\d+) fork_ms=([\d.]+) "
                      r"dump_ms=([\d.]+) child_pid=\d+", out)
    assert len(done) == 4, out
    for size, fork_ms, dump_ms in done:
        assert int(size) > 0 and float(fork_ms) <= float(dump_ms)
    assert "FAILED" not in out, out


def test_jcmd_returns_immediately(demo):
    """The parent's own dump is empty: jcmd reports the 9-byte end record
    (47 bytes gzipped) while the child writes the real file."""
    out, _, _ = demo
    assert re.search(r"jcmd \d+ GC.heap_dump -all \S+ -> Heap dump file created \[9 bytes", out), out


def test_kept_dump_parses(demo):
    out, _, keep = demo
    assert keep.exists(), out
    r = subprocess.run([sys.executable, f"{REPO}/experiments/heap-dumper-sanitizer/verify_hprof.py",
                        str(keep)], capture_output=True, text=True, timeout=120)
    keep.unlink()
    assert "HEAP_DUMP_END at EOF: True" in r.stdout, r.stdout + r.stderr


def test_patch_installed_and_reverted(demo):
    out, _, _ = demo
    assert "patched VM_HeapDumper::doit" in out, out
    assert "fork-heap-dumper: reverted on VMDeath" in out, out
