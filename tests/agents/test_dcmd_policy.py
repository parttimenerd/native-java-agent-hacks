"""experiments/dcmd-policy."""
import re

import pytest

from conftest import REPO, agent, run

def test_dcmd_policy_enforces_all_modes():
    out, code = run(["make", "-C", f"{REPO}/experiments/dcmd-policy", "test"], timeout=180)
    assert code == 0, f"dcmd-policy demo failed:\n{out}"
    assert out.count("DEMO-PASS") == 2, f"Expected both scenarios to pass:\n{out}"
    # scenario main: rate-limit window expiry proven (allowed,blocked,allowed-again)
    assert "system_gc=2/1" in out and "allowed=3 blocked=3" in out, \
        f"Expected scenario-main counters:\n{out}"
    # scenario jfr: first JFR.start allowed, repeat blocked; the refused
    # Thread.print policy also blocks JFR's internal periodic thread-dump dcmd —
    # visible in the per-source histogram folded in from attach-audit
    assert "jfr_start=1/1" in out, f"Expected scenario-jfr counters:\n{out}"
    assert re.search(r"src_internal=[1-9]", out), \
        f"Expected internal-source dcmd calls in by-source histogram:\n{out}"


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
    assert "system_gc" in out and "policy=refuse" in out, \
        f"missing configured-policy marker:\n{out}"
    assert "dcmd-policy: reverted all patches on VMDeath" in out, \
        f"missing revert marker:\n{out}"
