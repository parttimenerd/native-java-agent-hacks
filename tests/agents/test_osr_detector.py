"""experiments/osr-detector — compile_method vtable patches on C1 and C2.

OsrDemo spends its whole life in one loop in main(), so the only way to speed
it up is an OSR compile at the loop header (bci=4). The agent must classify
that as OSR (entry bci >= 0), attribute it to the right tier and name it.
"""
import re

from conftest import _run_agent_demo, assert_no_crash

DIR = "experiments/osr-detector"


def _run(extra_java, agent_opts=""):
    out, code = _run_agent_demo(DIR, "OsrDemo", extra_java=extra_java, agent_opts=agent_opts)
    assert_no_crash(out, code, f"osr-detector {extra_java}")
    assert code == 0, f"exit {code}:\n{out}"
    assert "OsrDemo done" in out, f"demo did not finish:\n{out}"
    return out


def _report(out):
    m = re.search(r"\[osr-detector\] (\d+) OSR compilations, (\d+) normal compilations", out)
    assert m, f"Missing summary line:\n{out}"
    entries = re.findall(r"\[osr-detector\]\s+OSR bci=(\d+)\s+C([12])\s+(\S+)", out)
    return int(m.group(1)), int(m.group(2)), [(int(b), t, n) for b, t, n in entries]


def test_counts_osr_and_normal_and_reverts():
    out = _run(["-XX:+TieredCompilation"])
    assert "osr-detector: patched Compiler::compile_method (C1)" in out, out
    assert "osr-detector: patched C2Compiler::compile_method (C2)" in out, out
    osr, normal, entries = _report(out)
    assert osr >= 1, f"Expected >=1 OSR compilation:\n{out}"
    assert normal >= 1, f"JDK startup always compiles something normally:\n{out}"
    assert 1 <= len(entries) <= 64, f"report lists {len(entries)} of {osr} OSR compiles"
    assert any(name == "OsrDemo::main" for _, _, name in entries), \
        f"Expected an OSR entry for OsrDemo::main:\n{out}"
    assert "osr-detector: patches reverted" in out, f"VMDeath revert missing:\n{out}"


def test_c1_only_reports_c1_tier():
    _osr, _normal, entries = _report(_run(["-XX:TieredStopAtLevel=1"]))
    main = [e for e in entries if e[2] == "OsrDemo::main"]
    assert main, f"no OSR entry for OsrDemo::main: {entries}"
    assert all(tier == "1" for _, tier, _ in entries), f"C2 entry under C1-only: {entries}"


def test_c2_only_reports_c2_tier():
    _osr, _normal, entries = _report(_run(["-XX:-TieredCompilation"]))
    assert any(name == "OsrDemo::main" for _, _, name in entries), entries
    assert all(tier == "2" for _, tier, _ in entries), f"C1 entry without tiering: {entries}"


def test_interpreter_only_sees_nothing():
    osr, normal, entries = _report(_run(["-Xint"]))
    assert (osr, normal, entries) == (0, 0, [])


def test_verbose_live_logs_each_osr():
    out = _run(["-XX:-TieredCompilation"], agent_opts="=verbose")
    live = re.findall(r"osr-detector: live OSR #(\d+) bci=(\d+) C([12]) (\S+)", out)
    osr, _normal, _entries = _report(out)
    assert live and len(live) <= osr, f"expected up to {osr} live lines:\n{out}"
    assert "OsrDemo::main" in {name for *_, name in live}, out


def test_quiet_option_keeps_report():
    out = _run(["-XX:+TieredCompilation"], agent_opts="=quiet")
    assert "[hotpatch]" not in out, f"quiet should silence agent info logs:\n{out}"
    osr, _normal, _entries = _report(out)
    assert osr >= 1, out
