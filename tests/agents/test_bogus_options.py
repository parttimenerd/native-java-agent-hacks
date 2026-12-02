"""Agent option strings are operator-controlled: bogus values must never crash the JVM."""
import pytest

from conftest import REPO, agent, assert_no_crash, lib_ext, run


@pytest.mark.parametrize("spec", [
    f"{REPO}/math-live/agent/libmath_live.{lib_ext()}=port=abc",
    f"{REPO}/math-live/agent/libmath_live.{lib_ext()}=port=-1",
    f"{REPO}/math-live/agent/libmath_live.{lib_ext()}=port=99999",
    f"{REPO}/math-live/agent/libmath_live.{lib_ext()}=xyzzy",
    f"{REPO}/thread-namer/libthread_namer.{lib_ext()}=xyzzy=1",
    f"{REPO}/thread-hider/libthread_hider.{lib_ext()}=xyzzy=1",
    f"{REPO}/tty-capture/libtty_compressor.{lib_ext()}=xyzzy=1",
], ids=["ml-port-alpha", "ml-port-neg", "ml-port-huge", "ml-garbage",
        "namer-garbage", "hider-garbage", "tty-garbage"])
def test_agents_survive_bogus_options(spec):
    """Agent option strings are operator-controlled. Bogus/edge values must
    never crash the JVM: loading may succeed (rc 0) or refuse cleanly (rc 1);
    an hs_err / fatal error is the only unacceptable outcome."""
    out, code = run(["java", f"-agentpath:{spec}", "-version"], timeout=60)
    assert_no_crash(out, code, f"bogus options {spec}")


# ── Optionless agents must also survive arbitrary option strings ─────────────
# These agents read no options at all, so a bogus string must be ignored without
# crashing. (dcmd-policy reads options and has its own strict-parser module.)

OPTIONLESS_AGENTS = [
    "gc-toggle", "safepoint-logger", "experiments/method-call-counter", "experiments/allocation-tracker",
    "experiments/suspend-immunity", "experiments/intrinsic-killer",
    "experiments/system-gc-interceptor", "experiments/structured-jvm-log-bridge",
    "experiments/heap-dumper-sanitizer", "experiments/jfr-throttle-override",
    "experiments/jfr-gz-writer", "experiments/jit-logger",
    "experiments/memory-pool-faker", "experiments/thread-dump-spy",
    "experiments/exception-suppressor",
]


@pytest.mark.parametrize("agent_dir", OPTIONLESS_AGENTS)
def test_optionless_agents_survive_bogus_options(agent_dir):
    out, code = run(["java", f"-agentpath:{agent(agent_dir)}=xyzzy=1", "-version"],
                    timeout=60)
    assert_no_crash(out, code, f"{agent_dir} bogus option")
