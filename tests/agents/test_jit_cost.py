"""experiments/jit-cost — C1 + C2 compile_method vtable patches, per-compile
wall-clock timing and a ranked VMDeath report."""
import re

import pytest

from conftest import _run_agent_demo, assert_no_crash

_D = "experiments/jit-cost"
_TIERED = ["-XX:+TieredCompilation", "-XX:CompileThreshold=200"]
_REPORT = re.compile(
    r"\[jit-cost\] (\d+) compilations, ([\d.]+) ms total "
    r"\(C1=(\d+)/([\d.]+)ms C2=(\d+)/([\d.]+)ms\)")
_ROW = re.compile(r"\[jit-cost\]\s+(\d+)\.\s+([\d.]+) ms\s+C([12])\s+(\S+::\S+)")


def _run(opts="", extra_java=None):
    out, code = _run_agent_demo(_D, "JitCostDemo", extra_java=extra_java or _TIERED,
                                agent_opts=f"={opts}" if opts else "")
    assert_no_crash(out, code, f"jit-cost opts={opts!r}")
    assert code == 0, f"exit {code}:\n{out}"
    assert "JitCostDemo done" in out, f"demo did not finish:\n{out}"
    return out


def _report(out):
    m = _REPORT.search(out)
    assert m, f"aggregate report missing:\n{out}"
    n, _total, c1, _c1ms, c2, _c2ms = m.groups()
    return int(n), int(c1), int(c2)


@pytest.fixture(scope="module")
def default_run():
    return _run()


def test_patches_both_compilers_and_reverts(default_run):
    assert "jit-cost: patched Compiler::compile_method (C1)" in default_run, default_run
    assert "jit-cost: patched C2Compiler::compile_method (C2)" in default_run, default_run
    assert "jit-cost: 2 patches reverted" in default_run, default_run


def test_report_counts_both_tiers(default_run):
    n, c1, c2 = _report(default_run)
    assert c1 >= 1 and c2 >= 1, f"expected compiles on both tiers:\n{default_run}"
    assert n == c1 + c2, f"total {n} != C1 {c1} + C2 {c2}"


def test_top_table_is_ranked_and_names_methods(default_run):
    """Default top=10: rows numbered 1..k, sorted by descending time, each
    naming a Java method (Class::method)."""
    assert "[jit-cost] slowest compiles:" in default_run, default_run
    rows = _ROW.findall(default_run)
    assert 1 <= len(rows) <= 10, f"unexpected row count {len(rows)}:\n{default_run}"
    assert [int(r[0]) for r in rows] == list(range(1, len(rows) + 1))
    times = [float(r[1]) for r in rows]
    assert times == sorted(times, reverse=True), f"table not ranked: {times}"
    assert any(r[3].startswith("JitCostDemo::") for r in rows), default_run


def test_top_option_limits_table():
    rows = _ROW.findall(_run("top=2"))
    assert len(rows) == 2, f"top=2 should keep exactly 2 rows, got {rows}"


def test_min_ms_filters_slow_table():
    """No compile of the tiny demo takes 100 s, so the table must be empty —
    while the aggregate counters still include every compile."""
    out = _run("min_ms=100000")
    assert "slowest compiles" not in out and not _ROW.search(out), out
    n, _c1, _c2 = _report(out)
    assert n >= 1, out


@pytest.mark.parametrize("opts,expect", [
    ("top=0", "invalid top='0' (1..64), keeping 10"),
    ("top=65", "invalid top='65' (1..64), keeping 10"),
    ("top=5x", "invalid top='5x' (1..64), keeping 10"),
    ("min_ms=-3", "invalid min_ms='-3' (>= 0), keeping 0"),
    ("min_ms=abc", "invalid min_ms='abc' (>= 0), keeping 0"),
], ids=["top-zero", "top-too-big", "top-trailing", "min-negative", "min-garbage"])
def test_invalid_options_reported_and_default_kept(opts, expect):
    out = _run(opts)
    assert expect in out, f"missing '{expect}':\n{out}"
    rows = _ROW.findall(out)
    assert 1 <= len(rows) <= 10, f"default top=10 not kept:\n{out}"


def test_quiet_keeps_report_only():
    out = _run("quiet")
    assert "[hotpatch]" not in out, f"quiet leaked INFO lines:\n{out}"
    _report(out)


def test_c1_only_when_tiered_stops_at_level_1():
    _n, c1, c2 = _report(_run(extra_java=["-XX:TieredStopAtLevel=1"]))
    assert c1 >= 1 and c2 == 0, f"expected C1-only compiles, got C1={c1} C2={c2}"


def test_c2_only_without_tiered_compilation():
    _n, c1, c2 = _report(_run(extra_java=["-XX:-TieredCompilation"]))
    assert c1 == 0 and c2 >= 1, f"expected C2-only compiles, got C1={c1} C2={c2}"


def test_interpreter_only_reports_zero():
    out = _run(extra_java=["-Xint"])
    assert _report(out) == (0, 0, 0), out
    assert "slowest compiles" not in out, out
    assert "patches reverted" in out, out
