"""techniques/vtable-shared-patch — patch a slot of the shared vtable (hp::VtablePatch analogue)."""

import pytest

from conftest import REPO, run

DIR = f"{REPO}/techniques/vtable-shared-patch"


@pytest.fixture(scope="module")
def demo_out():
    """Build the standalone demo once and return (output, exit code) of one run."""
    out, code = run(["make", "-C", DIR, "all"])
    assert code == 0, f"vtable-shared-patch build failed:\n{out}"
    return run([f"{DIR}/build/demo"], timeout=30)


def test_demo_exits_zero_and_prints_pass(demo_out):
    out, code = demo_out
    assert code == 0, f"vtable-shared-patch demo exited {code}:\n{out}"
    assert "PASS: vtable-shared-patch" in out, out
    assert "FAIL" not in out, out


def test_make_check_prints_pass():
    out, code = run(["make", "-s", "-C", DIR, "check"])
    assert code == 0, out
    assert "PASS: vtable-shared-patch" in out, out


def _section(out, start, end=None):
    """Text between the first `start` heading and the next `end` heading."""
    assert start in out, f"missing section {start!r}:\n{out}"
    text = out.split(start, 1)[1]
    return text.split(end, 1)[0] if end else text


def test_every_instance_is_hooked_including_new_ones(demo_out):
    out, _ = demo_out
    patched = _section(out, "After patch", "After revert")
    assert patched.count("[HOOK] intercepted speak()") == 3, out
    # The Dog constructed after the patch also dispatches through the hook.
    assert "a Dog created after the patch:\n  [HOOK] intercepted speak() call #3" in patched, out
    # Each hook chains to the original Dog::speak.
    assert patched.count("(original) Woof!") == 3, out


def test_no_hook_before_patch_or_after_revert(demo_out):
    out, _ = demo_out
    assert "[HOOK]" not in _section(out, "Before patch", "After patch"), out
    after = _section(out, "After revert", "Hook fired")
    assert "[HOOK]" not in after and after.count("(original) Woof!") == 3, out
    assert "Hook fired 3 time(s)" in out, out
