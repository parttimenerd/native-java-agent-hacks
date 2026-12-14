"""techniques/method-ptr-surgery — atomic entry-pointer swap (Method* surgery analogue)."""

import pytest

from conftest import REPO, run

DIR = f"{REPO}/techniques/method-ptr-surgery"


@pytest.fixture(scope="module")
def demo_out():
    """Build the standalone demo once and return (output, exit code) of one run."""
    out, code = run(["make", "-C", DIR, "all"])
    assert code == 0, f"method-ptr-surgery build failed:\n{out}"
    return run([f"{DIR}/build/demo"], timeout=30)


def test_demo_exits_zero_and_prints_pass(demo_out):
    out, code = demo_out
    assert code == 0, f"method-ptr-surgery demo exited {code}:\n{out}"
    assert "PASS: method-ptr-surgery" in out, out
    assert "FAIL" not in out, out


def test_make_check_prints_pass():
    out, code = run(["make", "-s", "-C", DIR, "check"])
    assert code == 0, out
    assert "PASS: method-ptr-surgery" in out, out


def _section(out, start, end=None):
    """Text between the first `start` heading and the next `end` heading."""
    assert start in out, f"missing section {start!r}:\n{out}"
    text = out.split(start, 1)[1]
    return text.split(end, 1)[0] if end else text


def test_before_surgery_calls_original_directly(demo_out):
    out, _ = demo_out
    before = _section(out, "Before surgery:", "After surgery")
    assert "[original] got arg=5" in before and "result = 10 " in before, out
    assert "[HOOK]" not in before, out


def test_hook_intercepts_and_chains_to_original(demo_out):
    out, _ = demo_out
    during = _section(out, "After surgery (hook installed):", "After revert:")
    assert during.count("[HOOK] intercepted") == 2, out
    # The hook must chain: each interception is followed by the original call.
    assert "intercepted arg=7, calling original\n  [original] got arg=7" in during, out
    assert "result = 14 " in during and "result = 6 " in during, out


def test_revert_restores_entry_pointer(demo_out):
    out, _ = demo_out
    after = _section(out, "After revert:")
    assert "[HOOK]" not in after, out
    assert "result = 10 " in after, out
    assert "entry_fn restored to original_impl: yes" in out, out
