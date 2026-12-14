"""techniques/inline-trampoline — in-place code patch + bounce stub (hp::InlinePatch analogue)."""
import platform
import re

import pytest

from conftest import REPO, run

DIR = f"{REPO}/techniques/inline-trampoline"


@pytest.fixture(scope="module")
def demo_out():
    """Build the standalone demo once and return (output, exit code) of one run."""
    out, code = run(["make", "-C", DIR, "all"])
    assert code == 0, f"inline-trampoline build failed:\n{out}"
    return run([f"{DIR}/build/demo"], timeout=30)


def test_demo_exits_zero_and_prints_pass(demo_out):
    out, code = demo_out
    assert code == 0, f"inline-trampoline demo exited {code}:\n{out}"
    assert "PASS: inline-trampoline" in out, out
    assert "FAIL" not in out, out


def test_make_check_prints_pass():
    out, code = run(["make", "-s", "-C", DIR, "check"])
    assert code == 0, out
    assert "PASS: inline-trampoline" in out, out


def _section(out, start, end=None):
    """Text between the first `start` heading and the next `end` heading."""
    assert start in out, f"missing section {start!r}:\n{out}"
    text = out.split(start, 1)[1]
    return text.split(end, 1)[0] if end else text


def test_reports_host_architecture(demo_out):
    out, _ = demo_out
    arch = {"arm64": "aarch64", "aarch64": "aarch64", "x86_64": "x86_64", "AMD64": "x86_64"}
    expected = arch.get(platform.machine())
    if expected is None:
        pytest.skip(f"unsupported machine {platform.machine()}")
    assert f"=== inline-trampoline demo ({expected}) ===" in out, out


def test_unpatched_add_is_original(demo_out):
    out, _ = demo_out
    before = _section(out, "Before patch:", "After patch:")
    assert "add(3, 4) = 7 " in before, out
    assert "[HOOK" not in before, out


def test_patched_add_goes_through_hook_and_original(demo_out):
    """Every call hits the hook, and the hook's call through the bounce stub
    still computes a + b (hook adds 1000)."""
    out, _ = demo_out
    patched = _section(out, "After patch:", "After revert:")
    assert re.findall(r"\[HOOK \w+\] intercepted add\((\d+), (\d+)\)", patched) == \
        [("3", "4"), ("10", "20")], out
    assert "add(3, 4) = 1007 " in patched, out
    assert "add(10, 20) = 1030 " in patched, out


def test_revert_restores_original_code(demo_out):
    out, _ = demo_out
    reverted = _section(out, "After revert:")
    assert "add(3, 4) = 7 " in reverted, out
    assert "[HOOK" not in reverted, out
    assert "Hook fired 2 time(s)" in out, out
