"""experiments/jit-logger — C2Compiler::compile_method vtable patch.

The per-compilation prefix goes to stderr while the method name is printed via
the JVM's tty (stdout), so these tests run the JVM with stderr merged into
stdout to see intact "[jit-logger] #N ... method= Class::name" lines.
"""
import re
import subprocess

from conftest import agent, agent_cp, assert_no_crash

DIR = "experiments/jit-logger"


def _run_merged(extra_java=(), agent_opts=""):
    cmd = ["java", f"-agentpath:{agent(DIR)}{agent_opts}", *extra_java,
           "-cp", agent_cp(DIR), "Demo"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, timeout=120)
    return r.stdout, r.returncode


def _observed(out):
    m = re.search(r"(\d+) compilations observed; patch reverted", out)
    assert m, f"Missing VMDeath summary:\n{out}"
    return int(m.group(1))


def test_logs_c2_compilations_and_reverts():
    out, code = _run_merged(["-XX:+TieredCompilation", "-XX:CompileThreshold=100"])
    assert_no_crash(out, code, "jit-logger")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(r"jit-logger: C2Compiler::compile_method patched at slot \d+", out), \
        f"Missing patch log:\n{out}"
    entries = re.findall(r"\[jit-logger\] #(\d+)\s+bci=(-?\d+)\s+install=(yes|no)", out)
    assert entries, f"Expected at least one compilation entry:\n{out}"
    assert _observed(out) >= len(entries) >= 1
    # Serial numbers are unique (no torn/merged records from parallel compiler threads).
    serials = [int(n) for n, _, _ in entries]
    assert len(serials) == len(set(serials)), f"duplicate serials:\n{out}"


def test_names_the_demo_methods():
    """print_short_name renders Class::method; Demo.sumLoop is hot enough to
    reach C2 both as a normal compile (bci=-1) and as an OSR compile (bci>=0)."""
    out, code = _run_merged()
    assert code == 0, out
    lines = re.findall(r"\[jit-logger\] #\d+\s+bci=(-?\d+)\s+install=\w+\s+method=\s*(\S+)", out)
    names = {name for _, name in lines}
    assert "Demo::sumLoop" in names, f"Demo::sumLoop never logged as a C2 compile:\n{out}"
    assert any(int(bci) == -1 for bci, _ in lines), f"no normal (bci=-1) compile:\n{out}"
    assert any(int(bci) >= 0 and name == "Demo::sumLoop" for bci, name in lines), \
        f"no OSR (bci>=0) compile of the sumLoop loop:\n{out}"


def test_c1_only_sees_no_c2_compilations():
    """Only C2 is hooked: capping tiered compilation at C1 leaves the hook idle."""
    out, code = _run_merged(["-XX:TieredStopAtLevel=1"])
    assert_no_crash(out, code, "jit-logger C1-only")
    assert code == 0, out
    assert "[jit-logger] #" not in out, f"unexpected C2 compile under C1-only:\n{out}"
    assert _observed(out) == 0


def test_quiet_option_keeps_records_but_silences_info():
    out, code = _run_merged(agent_opts="=quiet")
    assert code == 0, out
    assert "[hotpatch]" not in out, f"quiet should silence agent info logs:\n{out}"
    assert "[jit-logger] #1 " in out, f"records must still be logged:\n{out}"
