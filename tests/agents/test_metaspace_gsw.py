"""metaspace-grow-shrink-watch."""
import re

from conftest import REPO, agent, run

_AGENT = agent("experiments/metaspace-grow-shrink-watch")
_CP = f"{REPO}/experiments/metaspace-grow-shrink-watch"
# A low initial MetaspaceSize forces the threshold to actually grow as the demo
# retains hidden classes; a high cap leaves room to climb.
_FLAGS = ["-XX:MetaspaceSize=8m", "-XX:MaxMetaspaceSize=512m"]


def _run(opts=""):
    lib = f"{_AGENT}={opts}" if opts else _AGENT
    return run([
        "java", *_FLAGS, f"-agentpath:{lib}", "-cp", _CP, "MetaspaceGswDemo",
    ], timeout=180)


def test_patches_compute_new_size_and_reverts():
    out, code = _run()
    assert code == 0, f"exited {code}:\n{out}"
    assert "patched MetaspaceGC::compute_new_size" in out, \
        f"inline patch not reported:\n{out}"
    assert "MetaspaceGswDemo done" in out, f"demo did not finish:\n{out}"
    assert "patches reverted" in out, f"VMDeath revert missing:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]


def test_counts_grow_decisions_and_tracks_trajectory():
    """Growing committed Metaspace past a low initial threshold must yield at
    least one GROW decision and a rising capacity_until_GC trajectory."""
    out, code = _run()
    assert code == 0, f"exited {code}:\n{out}"
    m = re.search(
        r"\[metaspace-gsw\] (\d+) threshold decisions: (\d+) grow, (\d+) shrink, (\d+) steady",
        out)
    assert m, f"summary line missing:\n{out}"
    calls, grow, shrink, steady = (int(g) for g in m.groups())
    assert calls >= 1, f"no threshold decisions observed:\n{out}"
    assert grow >= 1, f"expected >=1 grow decision, got {grow}:\n{out}"
    assert calls == grow + shrink + steady, \
        f"decision counts do not sum: {calls} != {grow}+{shrink}+{steady}"
    t = re.search(r"capacity_until_GC ranged (\d+) \.\. (\d+) bytes", out)
    assert t, f"trajectory line missing:\n{out}"
    lo, hi = int(t.group(1)), int(t.group(2))
    assert hi > lo, f"threshold never moved: {lo}..{hi}"


def test_verbose_logs_each_decision():
    out, code = _run("verbose")
    assert code == 0, f"exited {code}:\n{out}"
    lines = re.findall(
        r"\[metaspace-gsw\] (grow|shrink|steady): capacity_until_GC \d+ -> \d+ bytes", out)
    assert lines, f"no verbose per-decision lines:\n{out}"
    # Every decision class the hook reports is one of grow/shrink/steady.
    assert all(d in ("grow", "shrink", "steady") for d in lines)
