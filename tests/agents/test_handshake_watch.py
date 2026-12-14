"""experiments/handshake-watch — VM_HandshakeAllThreads::doit vtable patch.

HandshakeDemo deterministically triggers one deoptimization handshake (it
breaks a class-hierarchy assumption of JIT-compiled code), so the agent must
count at least one. JFR adds its own handshakes on top.
"""
import re

from conftest import _run_agent_demo, agent, assert_no_crash, run

DIR = "experiments/handshake-watch"


def _report(out):
    m = re.search(r"\[handshake-watch\] (\d+) all-threads handshakes, ([\d.]+) ms total, "
                  r"max ([\d.]+) ms", out)
    assert m, f"Missing handshake report:\n{out}"
    return int(m.group(1)), float(m.group(2)), float(m.group(3))


def _run_demo(extra_java=None, agent_opts=""):
    out, code = _run_agent_demo(DIR, "HandshakeDemo", extra_java=extra_java,
                                agent_opts=agent_opts)
    assert_no_crash(out, code, "handshake-watch")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "HandshakeDemo done" in out, f"demo did not finish:\n{out}"
    return out


def test_counts_deopt_handshake_and_reverts():
    out = _run_demo()
    assert "handshake-watch: patched VM_HandshakeAllThreads::doit" in out, \
        f"patch log missing:\n{out}"
    count, total_ms, max_ms = _report(out)
    assert count >= 1, f"CHA deoptimization should force a handshake:\n{out}"
    assert 0 <= max_ms <= total_ms, out
    assert "patches reverted" in out, f"VMDeath revert missing:\n{out}"


def test_jfr_driven_handshakes(tmp_path):
    """JFR's periodic tasks also drive all-threads handshakes. Route the JFR
    repository + recording into tmp so no hotspot-pid-*.jfr lands in cwd."""
    repo = tmp_path / "jfrrepo"
    repo.mkdir()
    out = _run_demo(extra_java=[
        f"-XX:FlightRecorderOptions=repository={repo}",
        f"-XX:StartFlightRecording=duration=3s,filename={repo}/rec.jfr",
    ])
    count, _, _ = _report(out)
    assert count >= 1, out


def test_verbose_logs_each_handshake():
    out = _run_demo(agent_opts="=verbose")
    live = re.findall(r"handshake-watch: handshake took (\d+) us", out)
    count, _, _ = _report(out)
    assert len(live) == count >= 1, f"expected one live line per handshake:\n{out}"


def test_quiet_option_keeps_report():
    out = _run_demo(agent_opts="=quiet")
    assert "[hotpatch]" not in out, f"quiet should silence agent info logs:\n{out}"
    assert _report(out)[0] >= 1, out


def test_trivial_program_is_unaffected(tmp_path):
    src = tmp_path / "Hello.java"
    src.write_text("public class Hello { public static void main(String[] a) {"
                   " System.out.println(\"hello done\"); } }")
    out, code = run(["java", f"-agentpath:{agent(DIR)}", str(src)], timeout=60)
    assert_no_crash(out, code, "handshake-watch trivial")
    assert code == 0 and "hello done" in out, out
    _report(out)  # report still printed (count may be 0)
