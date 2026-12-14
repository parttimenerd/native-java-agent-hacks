"""experiments/dcmd-policy — per-command allow/audit/refuse/rate-limit policies
on DCmd::execute vtable slots.

The two demo scenarios (each drives the agent with real `jcmd` calls against
its own JVM) run once per module; assertions inspect the captured output.
"""
import re

import pytest

from conftest import agent, agent_cp, assert_no_crash, run

_D = "experiments/dcmd-policy"
_OPTS_MAIN = ("system_gc=rate-limit:2000,heap_dump=refuse,jfr_start=refuse,"
              "thread_dump_to_file=audit")
_OPTS_JFR = "thread_dump=refuse,jfr_start=rate-limit:60000"


def _run_scenario(opts, scenario):
    out, code = run(["java", f"-agentpath:{agent(_D)}={opts}", "-cp", agent_cp(_D),
                     "Demo", scenario], timeout=180)
    assert_no_crash(out, code, f"dcmd-policy scenario {scenario}")
    assert code == 0, f"scenario {scenario} exited {code}:\n{out}"
    assert "DEMO-PASS" in out, f"scenario {scenario} failed:\n{out}"
    return out


@pytest.fixture(scope="module")
def main_out():
    return _run_scenario(_OPTS_MAIN, "main")


@pytest.fixture(scope="module")
def jfr_out():
    return _run_scenario(_OPTS_JFR, "jfr")


def test_main_scenario_counters(main_out):
    """rate-limit: allowed, blocked, allowed again after the 2 s window;
    refuse: never forwarded; audit: forwarded once."""
    m = re.search(r"^DCMD-POLICY .*$", main_out, re.M)
    assert m, main_out
    summary = m.group(0)
    for token in ("system_gc=2/1", "heap_dump=0/1", "jfr_start=0/1",
                  "thread_dump_to_file=1/0", "allowed=3 blocked=3", "src_attach=6"):
        assert token in summary, f"missing {token!r} in {summary!r}"


def test_main_scenario_log_lines(main_out):
    assert re.search(r"\[dcmd-policy\] rate-limit GC\.run seq=1 source=AttachAPI\(2\) blocked, "
                     r"window_remaining_ms=\d+", main_out), main_out
    assert "[dcmd-policy] refused GC.heap_dump seq=1 source=AttachAPI(2)" in main_out, main_out
    assert "[dcmd-policy] refused JFR.start seq=1 source=AttachAPI(2)" in main_out, main_out
    # audit brackets the forwarded call: 'before' strictly precedes 'after'
    before = main_out.find("audit Thread.dump_to_file seq=1 source=AttachAPI(2) phase=before")
    after = main_out.find("audit Thread.dump_to_file seq=1 source=AttachAPI(2) phase=after")
    assert 0 <= before < after, f"audit before/after lines missing or misordered:\n{main_out}"


def test_main_scenario_reverts_and_prints_final_counters(main_out):
    assert "dcmd-policy: 4 patches reverted" in main_out, main_out
    assert ("[dcmd-policy] final counters: system_gc=2/1 heap_dump=0/1 thread_dump_to_file=1/0 "
            "jfr_start=0/1 | by-source: attach=6") in main_out, main_out
    assert "dcmd-policy: reverted all patches on VMDeath" in main_out, main_out


def test_jfr_scenario_counters(jfr_out):
    """First JFR.start allowed, repeat blocked; the refused Thread.print policy
    also blocks JFR's internal periodic thread-dump dcmd (source=Internal)."""
    assert "jfr_start=1/1" in jfr_out, jfr_out
    assert re.search(r"src_internal=[1-9]", jfr_out), jfr_out
    assert "source=Internal(1) — refused by policy" in jfr_out, jfr_out
    assert "dcmd-policy: 2 patches reverted" in jfr_out, jfr_out


def test_only_configured_commands_are_patched():
    """Commands not named in the options keep their original vtable slot."""
    out, code = run(["java", f"-agentpath:{agent(_D)}=heap_dump=refuse", "-version"],
                    timeout=60)
    assert code == 0, out
    assert out.count("VtablePatch: applied") == 1, f"expected exactly one patch:\n{out}"
    assert "HeapDumpDCmd" in out, out
    assert "dcmd-policy: 1 patches reverted" in out, out


def test_no_options_patches_nothing():
    out, code = run(["java", f"-agentpath:{agent(_D)}", "-version"], timeout=60)
    assert code == 0, out
    assert "VtablePatch: applied" not in out, out
    assert "dcmd-policy: reverted all patches on VMDeath" in out, out


def test_rate_limit_default_window():
    out, code = run(["java", f"-agentpath:{agent(_D)}=system_gc=rate-limit", "-version"],
                    timeout=60)
    assert code == 0, out
    assert "policy=rate-limit window_ms=60000" in out, out


# ── option parser robustness: strict, typo-proof, never crashes ─────────────
# Policy tokens must match exactly; "refuse2" must not silently become REFUSE,
# a negative rate-limit window must not become a valid one, an oversized token
# must not overflow the fixed 128-char token buffer, and a command name that is
# not a known dcmd must be reported, not enforced. All must keep the JVM alive.

BOGUS_POLICY_OPTS = [
    "system_gc=refuse2",          # unknown policy — typo of refuse
    "system_gc=audi",             # unknown policy — typo of audit
    "system_gc=",                 # empty policy value
    "system_gc=rate-limit:-5",    # negative window rejected by strtoull
    "system_gc=rate-limit:0",     # zero window rejected explicitly
    "system_gc=rate-limit:12x",   # trailing garbage after the number
    "no_such_dcmd=refuse",        # unknown command name
    "system_gc=" + "a" * 300,     # oversized token — must truncate safely
]


@pytest.mark.parametrize("opts", BOGUS_POLICY_OPTS,
                         ids=["refuse2", "audi", "empty", "rl-neg", "rl-zero",
                              "rl-trailing", "unknown-cmd", "oversized"])
def test_dcmd_policy_rejects_bogus_options_without_crash(opts):
    lib = agent("experiments/dcmd-policy")
    out, code = run(["java", f"-agentpath:{lib}={opts}", "-version"], timeout=60)
    assert code in (0, 1), f"rc={code} for option '{opts[:40]}...':\n{out}"
    assert "A fatal error has been detected" not in out, out
    assert "hs_err" not in out, out


@pytest.mark.parametrize("opts,expect_err", [
    ("system_gc=refuse2", "unknown policy 'refuse2'"),
    ("system_gc=rate-limit:-5", "invalid rate-limit window"),
    ("no_such_dcmd=refuse", "unknown command name 'no_such_dcmd'"),
], ids=["unknown-policy", "bad-window", "unknown-command"])
def test_dcmd_policy_reports_bogus_options(opts, expect_err):
    """Strictness is observable: a typo'd or unknown token is reported, not
    silently enforced or silently ignored."""
    lib = agent("experiments/dcmd-policy")
    out, code = run(["java", f"-agentpath:{lib}={opts}", "-version"], timeout=60)
    assert expect_err in out, f"missing '{expect_err}' for '{opts}':\n{out}"


def test_dcmd_policy_valid_minimal_config_applies():
    """A correct minimal spec configures the policy (HP_INFO marker) and the
    agent still reverts cleanly on VMDeath."""
    lib = agent("experiments/dcmd-policy")
    out, code = run(["java", f"-agentpath:{lib}=system_gc=refuse", "-version"],
                    timeout=60)
    assert code == 0, f"rc={code}:\n{out}"
    assert re.search(r"system_gc\s+\(GC\.run\) policy=refuse$", out, re.M), \
        f"missing configured-policy marker:\n{out}"
    assert "dcmd-policy: reverted all patches on VMDeath" in out, \
        f"missing revert marker:\n{out}"
