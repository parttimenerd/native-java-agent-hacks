"""techniques/template-interpreter-patch — iconst_0 dispatch-table wrapper codelets."""
import re

import pytest

from conftest import REPO, agent, agent_cp, assert_no_crash, run

DIR = "techniques/template-interpreter-patch"


@pytest.fixture(scope="module", autouse=True)
def built():
    out, code = run(["make", "-C", f"{REPO}/{DIR}", "all"])
    assert code == 0, f"template-interpreter-patch build failed:\n{out}"


def _java(*flags, program=None):
    """Run java with the agent; `program` defaults to the Demo class."""
    program = program or ["-cp", agent_cp(DIR), "Demo"]
    return run(["java", *flags, f"-agentpath:{agent(DIR)}", *program], timeout=120)


def _hook_count(out):
    m = re.search(r"iconst_0 hook fired (\d+) time\(s\): (PASS|FAIL)", out)
    assert m, f"no hook-count line:\n{out}"
    return int(m.group(1))


@pytest.fixture(scope="module")
def xint_run():
    return _java("-Xint")


def test_xint_patches_all_tos_states_and_hook_fires(xint_run):
    out, code = xint_run
    assert code == 0, f"exit {code}:\n{out}"
    assert_no_crash(out, code, "template-interpreter-patch -Xint")
    assert "patched iconst_0 in 10 TOS states" in out, out
    assert _hook_count(out) > 0, out


def test_wrappers_preserve_bytecode_semantics(xint_run):
    """Every iconst_0 runs through a wrapper; the program result must be unchanged."""
    out, _ = xint_run
    assert "sum(0..999) = 499500" in out, out


def test_tables_reverted_on_vmdeath(xint_run):
    out, _ = xint_run
    assert "reverted iconst_0 in 10 TOS states" in out, out
    # Revert happens after the hook count is reported, i.e. at VMDeath.
    assert out.index("hook fired") < out.index("reverted iconst_0"), out


def test_hook_fires_without_xint_during_startup():
    """Without -Xint everything still starts interpreted, so the hook fires."""
    out, code = _java()
    assert code == 0, f"exit {code}:\n{out}"
    assert "sum(0..999) = 499500" in out, out
    assert _hook_count(out) > 0, out


def test_version_only_run_is_clean():
    out, code = _java("-Xint", program=["-version"])
    assert code == 0, f"exit {code}:\n{out}"
    assert_no_crash(out, code, "template-interpreter-patch -version")
    assert _hook_count(out) > 0, out
    assert "reverted iconst_0 in 10 TOS states" in out, out


def test_make_check_prints_pass():
    out, code = run(["make", "-s", "-C", f"{REPO}/{DIR}", "check"], timeout=180)
    assert code == 0, out
    assert "PASS: template-interpreter-patch" in out, out
