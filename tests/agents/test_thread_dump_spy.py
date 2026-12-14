"""experiments/thread-dump-spy — doit() vtable patches on the thread-dump VM ops.

Every thread-dump path must be observed: ThreadMXBean (VM_ThreadDump),
jcmd Thread.print / SIGQUIT (VM_PrintThreads + VM_FindDeadlocks).
"""
import re
import signal
import subprocess
import sys

import pytest

from conftest import _run_agent_demo, agent, assert_no_crash, run

DIR = "experiments/thread-dump-spy"

# Prints READY once main() runs (signal handlers are installed by then), then
# sleeps so the test can send SIGQUIT.
READY_SLEEPER = ("public class ReadySleeper { public static void main(String[] a)"
                 " throws Exception { System.out.println(\"READY\"); System.out.flush();"
                 " Thread.sleep(Long.parseLong(a[0])); System.out.println(\"sleeper done\"); } }")


def _observed(out):
    m = re.search(r"(\d+) thread dump\(s\) observed; patch reverted", out)
    assert m, f"Missing VMDeath summary:\n{out}"
    return int(m.group(1))


def _ops(out):
    """[(serial, class, phase)] for every spy line."""
    return [(int(n), cls, phase) for cls, n, phase in re.findall(
        r"thread-dump-spy: (VM_\w+)::doit\(\) #(\d+) — (executing at safepoint|snapshot complete)",
        out)]


def test_demo_observes_all_dump_paths():
    out, code = _run_agent_demo(DIR, "Demo")
    assert_no_crash(out, code, "thread-dump-spy demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "patched doit() on 3 concrete op classes" in out, f"Missing patch log:\n{out}"
    # ThreadMXBean path must hit VM_ThreadDump; the jcmd Thread.print the demo
    # runs must hit VM_PrintThreads + VM_FindDeadlocks (JDK 24+ redesign).
    classes = {cls for _, cls, _ in _ops(out)}
    assert {"VM_ThreadDump", "VM_PrintThreads", "VM_FindDeadlocks"} <= classes, \
        f"Expected all three op classes to fire:\n{out}"
    assert _observed(out) >= 4, f"Expected >=4 observed ops (2 MXBean + dcmd pair):\n{out}"
    assert "Demo done." in out, out


def test_each_op_reports_start_then_completion():
    """The hook brackets the original doit(): for each serial the 'executing'
    line precedes 'snapshot complete', and serials are unique per op."""
    out, code = _run_agent_demo(DIR, "Demo")
    assert code == 0, out
    seen = {}
    for serial, cls, phase in _ops(out):
        seen.setdefault(serial, []).append((cls, phase))
    assert seen, out
    for serial, events in seen.items():
        assert events == [(events[0][0], "executing at safepoint"),
                          (events[0][0], "snapshot complete")], \
            f"op #{serial} not bracketed correctly: {events}\n{out}"
    assert sorted(seen) == list(range(1, len(seen) + 1)), f"serial gap: {sorted(seen)}"
    assert _observed(out) == len(seen)


@pytest.mark.skipif(sys.platform == "win32", reason="SIGQUIT is POSIX-only")
def test_sigquit_dump_is_observed(tmp_path):
    src = tmp_path / "ReadySleeper.java"
    src.write_text(READY_SLEEPER)
    subprocess.run(["javac", "-d", str(tmp_path), str(src)], check=True, timeout=60)
    proc = subprocess.Popen(
        ["java", f"-agentpath:{agent(DIR)}", "-cp", str(tmp_path), "ReadySleeper", "3000"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        lines = []
        for line in proc.stdout:
            lines.append(line)
            if line.strip() == "READY":
                break
        proc.send_signal(signal.SIGQUIT)
        rest, _ = proc.communicate(timeout=60)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.communicate()
    out = "".join(lines) + rest
    assert_no_crash(out, proc.returncode, "thread-dump-spy SIGQUIT")
    assert proc.returncode == 0 and "sleeper done" in out, out
    classes = [cls for _, cls, _ in _ops(out)]
    assert "VM_PrintThreads" in classes, f"SIGQUIT dump not observed:\n{out}"
    assert "VM_ThreadDump" not in classes, f"no MXBean dump was requested:\n{out}"


def test_no_dump_no_report(tmp_path):
    src = tmp_path / "Quiet.java"
    src.write_text("public class Quiet { public static void main(String[] a) {"
                   " System.out.println(\"quiet done\"); } }")
    out, code = run(["java", f"-agentpath:{agent(DIR)}", str(src)], timeout=60)
    assert_no_crash(out, code, "thread-dump-spy idle")
    assert code == 0 and "quiet done" in out, out
    assert not _ops(out), f"spy fired without any dump:\n{out}"
    assert _observed(out) == 0


def test_quiet_option_silences_info_but_keeps_spy_lines():
    out, code = _run_agent_demo(DIR, "Demo", agent_opts="=quiet")
    assert code == 0, out
    assert "[hotpatch]" not in out, f"quiet should silence agent info logs:\n{out}"
    assert _ops(out), f"spy lines are the agent's output and must stay:\n{out}"
