"""techniques/find-symbol — runtime symbol-table scan (hp::find_symbol analogue)."""
import platform
import re

import pytest

from conftest import REPO, run

DIR = f"{REPO}/techniques/find-symbol"


@pytest.fixture(scope="module")
def demo_out():
    """Build the standalone demo once and return (output, exit code) of one run."""
    out, code = run(["make", "-C", DIR, "all"])
    assert code == 0, f"find-symbol build failed:\n{out}"
    return run([f"{DIR}/build/demo"], timeout=30)


def test_demo_exits_zero_and_prints_pass(demo_out):
    out, code = demo_out
    assert code == 0, f"find-symbol demo exited {code}:\n{out}"
    assert "PASS: find-symbol" in out, out
    assert "FAIL" not in out, out


def test_make_check_prints_pass():
    out, code = run(["make", "-s", "-C", DIR, "check"])
    assert code == 0, out
    assert "PASS: find-symbol" in out, out


def _section(out, start, end=None):
    """Text between the first `start` heading and the next `end` heading."""
    assert start in out, f"missing section {start!r}:\n{out}"
    text = out.split(start, 1)[1]
    return text.split(end, 1)[0] if end else text


def test_discovered_address_is_a_real_pointer(demo_out):
    out, _ = demo_out
    m = re.search(r"discovered address: (0x[0-9a-f]+)", out)
    assert m and int(m.group(1), 16) != 0, out


def test_address_matches_dlsym_on_macos(demo_out):
    """On macOS the scan must find exactly the address dyld resolves. (On Linux
    the demo tolerates a difference, e.g. IFUNC/interposition, and relies on
    the call-through check instead.)"""
    if platform.system() != "Darwin":
        pytest.skip("address equality only asserted on macOS")
    out, _ = demo_out
    assert "(match)" in out, out


def test_calls_through_discovered_pointer(demo_out):
    out, _ = demo_out
    assert '"3 + 4 = 7": PASS' in out, out
    assert '"hello-world": PASS' in out, out


def test_missing_symbol_and_library_return_null(demo_out):
    out, _ = demo_out
    assert "missing symbol  → nullptr: PASS" in out, out
    assert "missing library → nullptr: PASS" in out, out
