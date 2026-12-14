"""techniques/vtable-instance-patch — private vtable copy for one object (hp::InstanceVtablePatch analogue)."""

import pytest

from conftest import REPO, run

DIR = f"{REPO}/techniques/vtable-instance-patch"


@pytest.fixture(scope="module")
def demo_out():
    """Build the standalone demo once and return (output, exit code) of one run."""
    out, code = run(["make", "-C", DIR, "all"])
    assert code == 0, f"vtable-instance-patch build failed:\n{out}"
    return run([f"{DIR}/build/demo"], timeout=30)


def test_demo_exits_zero_and_prints_pass(demo_out):
    out, code = demo_out
    assert code == 0, f"vtable-instance-patch demo exited {code}:\n{out}"
    assert "PASS: vtable-instance-patch" in out, out
    assert "FAIL" not in out, out


def test_make_check_prints_pass():
    out, code = run(["make", "-s", "-C", DIR, "check"])
    assert code == 0, out
    assert "PASS: vtable-instance-patch" in out, out


def _section(out, start, end=None):
    """Text between the first `start` heading and the next `end` heading."""
    assert start in out, f"missing section {start!r}:\n{out}"
    text = out.split(start, 1)[1]
    return text.split(end, 1)[0] if end else text


def test_only_the_patched_instance_is_hooked(demo_out):
    out, _ = demo_out
    patched = _section(out, "After patch", "After revert:")
    fido = _section(patched, "fido:", "rex:")
    rex = _section(patched, "rex:")
    assert fido.count("[HOOK]") == 1 and "Woof! (original)" in fido, out
    assert "[HOOK]" not in rex and "Woof! (original)" in rex, out


def test_rtti_survives_vtable_clone(demo_out):
    """The clone copies the Itanium prefix (offset-to-top, RTTI), so typeid
    still works on the patched object."""
    out, _ = demo_out
    assert "typeid(fido) is still Dog: yes" in out, out


def test_revert_restores_shared_vtable(demo_out):
    out, _ = demo_out
    after = _section(out, "After revert:", "Hook fired")
    assert "[HOOK]" not in after, out
    assert after.count("Woof! (original)") == 2, out
    assert "Hook fired 1 time(s)" in out, out
