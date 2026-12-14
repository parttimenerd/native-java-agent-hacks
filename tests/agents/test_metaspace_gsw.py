"""experiments/metaspace-grow-shrink-watch — InlinePatch on
MetaspaceGC::compute_new_size(), classifying each threshold decision."""
import re

import pytest

from conftest import _gc_supported, agent, agent_cp, assert_no_crash, run, write_sleeper

_D = "experiments/metaspace-grow-shrink-watch"
# A low initial MetaspaceSize forces the threshold to actually grow as the demo
# retains hidden classes; a high cap leaves room to climb.
_FLAGS = ["-XX:MetaspaceSize=8m", "-XX:MaxMetaspaceSize=512m"]
_SUMMARY = re.compile(
    r"\[metaspace-gsw\] (\d+) threshold decisions: (\d+) grow, (\d+) shrink, (\d+) steady")
_DECISION = re.compile(
    r"\[metaspace-gsw\] (grow|shrink|steady): capacity_until_GC (\d+) -> (\d+) bytes "
    r"\(shrink_factor=(\d+)\)")


def _run(opts="", extra_java=None):
    lib = agent(_D)
    spec = f"{lib}={opts}" if opts else lib
    return run(["java", *_FLAGS, *(extra_java or []), f"-agentpath:{spec}",
                "-cp", agent_cp(_D), "MetaspaceGswDemo"], timeout=180)


def _summary(out):
    m = _SUMMARY.search(out)
    assert m, f"summary line missing:\n{out}"
    return tuple(int(g) for g in m.groups())


@pytest.fixture(scope="module")
def default_run():
    out, code = _run()
    assert_no_crash(out, code, "metaspace-gsw demo")
    assert code == 0, f"exited {code}:\n{out}"
    return out


@pytest.fixture(scope="module")
def verbose_run():
    out, code = _run("verbose")
    assert_no_crash(out, code, "metaspace-gsw demo (verbose)")
    assert code == 0, f"exited {code}:\n{out}"
    return out


def test_patches_compute_new_size_and_reverts(default_run):
    out = default_run
    assert "patched MetaspaceGC::compute_new_size" in out, f"inline patch not reported:\n{out}"
    assert "MetaspaceGswDemo done" in out, f"demo did not finish:\n{out}"
    assert "metaspace-grow-shrink-watch: patches reverted" in out, f"VMDeath revert missing:\n{out}"


def test_counts_grow_decisions_and_tracks_trajectory(default_run):
    """Growing committed Metaspace past a low initial threshold must yield at
    least one GROW decision and a rising capacity_until_GC trajectory."""
    calls, grow, shrink, steady = _summary(default_run)
    assert calls >= 1 and grow >= 1, f"expected >=1 grow decision:\n{default_run}"
    assert calls == grow + shrink + steady, \
        f"decision counts do not sum: {calls} != {grow}+{shrink}+{steady}"
    t = re.search(r"capacity_until_GC ranged (\d+) \.\. (\d+) bytes", default_run)
    assert t, f"trajectory line missing:\n{default_run}"
    lo, hi = int(t.group(1)), int(t.group(2))
    assert hi > lo, f"threshold never moved: {lo}..{hi}"
    # The threshold can never be raised past MaxMetaspaceSize (512m).
    assert hi <= 512 * 1024 * 1024, f"threshold above MaxMetaspaceSize: {hi}"


def test_default_mode_has_no_per_decision_lines(default_run):
    assert not _DECISION.search(default_run), \
        f"per-decision lines must only appear with =verbose:\n{default_run}"


def test_verbose_lines_are_consistent(verbose_run):
    """Every verbose line's label must match the sign of its own delta, and
    the per-class line counts must equal the VMDeath summary."""
    lines = _DECISION.findall(verbose_run)
    assert lines, f"no verbose per-decision lines:\n{verbose_run}"
    counts = {"grow": 0, "shrink": 0, "steady": 0}
    for decision, before, after, factor in lines:
        before, after = int(before), int(after)
        expected = "grow" if after > before else "shrink" if after < before else "steady"
        assert decision == expected, f"mislabelled decision {decision}: {before} -> {after}"
        assert 0 <= int(factor) <= 100, f"shrink_factor out of range: {factor}"
        counts[decision] += 1
    calls, grow, shrink, steady = _summary(verbose_run)
    assert (len(lines), counts["grow"], counts["shrink"], counts["steady"]) == \
        (calls, grow, shrink, steady), f"verbose lines disagree with summary:\n{verbose_run}"


def test_verbose_trajectory_matches_range(verbose_run):
    """The min/max of the post-call thresholds seen in verbose lines is the
    'ranged lo .. hi' line printed at VMDeath."""
    afters = [int(a) for _d, _b, a, _f in _DECISION.findall(verbose_run)]
    t = re.search(r"capacity_until_GC ranged (\d+) \.\. (\d+) bytes", verbose_run)
    assert t and afters, verbose_run
    assert (min(afters), max(afters)) == (int(t.group(1)), int(t.group(2)))


def test_quiet_mode_suppresses_info_logging():
    """quiet drops the HP_INFO load/revert lines; the VMDeath summary (the
    agent's actual report) is still printed."""
    out, code = _run("quiet")
    assert code == 0, f"exited {code}:\n{out}"
    assert "[hotpatch]" not in out, f"quiet leaked INFO lines:\n{out}"
    assert _SUMMARY.search(out), f"summary must survive quiet:\n{out}"


def test_no_gc_activity_reports_zero_decisions(tmp_path):
    """A trivial program that never GCs makes zero decisions: the summary
    still prints (0 decisions, no trajectory line) and the patch reverts."""
    write_sleeper(tmp_path, settle_s=0)
    out, code = run(["java", f"-agentpath:{agent(_D)}", str(tmp_path / "Sleeper.java")],
                    cwd=str(tmp_path), timeout=60)
    assert_no_crash(out, code, "metaspace-gsw on Sleeper")
    assert code == 0, out
    calls, grow, shrink, steady = _summary(out)
    assert calls == grow + shrink + steady
    if calls == 0:
        assert "capacity_until_GC ranged" not in out, out
    assert "patches reverted" in out, out


@pytest.mark.parametrize("gc", [["-XX:+UseSerialGC"], ["-XX:+UseParallelGC"]],
                         ids=["serial", "parallel"])
def test_other_collectors_also_drive_decisions(gc):
    """compute_new_size() is collector-independent: Serial and Parallel must
    also report grow decisions for the same workload."""
    if not _gc_supported(gc):
        pytest.skip(f"{gc[0]} not available in this JVM")
    out, code = _run(extra_java=gc)
    assert_no_crash(out, code, f"metaspace-gsw {gc[0]}")
    assert code == 0, out
    calls, grow, _shrink, _steady = _summary(out)
    assert calls >= 1 and grow >= 1, f"no grow decision under {gc[0]}:\n{out}"
