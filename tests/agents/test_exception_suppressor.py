"""experiments/exception-suppressor — comprehensive tests."""
import re
import subprocess

import pytest

from conftest import REPO, lib_ext, agent, run

_D = "experiments/exception-suppressor"
_LIB = f"{REPO}/{_D}/libexception_suppressor.{lib_ext()}"
_INJ = f"{REPO}/{_D}/libinjector.{lib_ext()}"
_CP = f"{REPO}/{_D}"


def test_exception_suppressor_suppresses_async_exception():
    """Injector throws 5 async exceptions; suppressor must swallow all."""
    out, code = run(
        ["java", f"-agentpath:{_LIB}", f"-agentpath:{_INJ}", "-cp", _CP, "Demo"],
        timeout=90)
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out, f"Suppression failed:\n{out}"


def test_exception_suppressor_counter_exact():
    """The revert log must report exactly 5 suppressions — one per injection type."""
    out, code = run(
        ["java", f"-agentpath:{_LIB}", f"-agentpath:{_INJ}", "-cp", _CP, "Demo"],
        timeout=90)
    assert code == 0, f"demo exited {code}:\n{out}"
    m = re.search(r"(\d+) exception\(s\) suppressed; patch reverted", out)
    assert m, f"expected counter line not found:\n{out}"
    count = int(m.group(1))
    assert count == 5, f"expected 5 suppressions, got {count}:\n{out}"


def test_exception_suppressor_patch_load_message():
    """Agent must log that the patch was applied."""
    out, code = run(
        ["java", f"-agentpath:{_LIB}", f"-agentpath:{_INJ}", "-cp", _CP, "Demo"],
        timeout=90)
    assert code == 0, f"exit {code}:\n{out}"
    assert "AsyncExceptionHandshake::do_thread patched" in out, \
        f"Missing patch-applied message:\n{out}"


def test_exception_suppressor_reverts_on_vmdeath():
    """The VMDeath handler must revert the patch and log it."""
    out, code = run(
        ["java", f"-agentpath:{_LIB}", f"-agentpath:{_INJ}", "-cp", _CP, "Demo"],
        timeout=90)
    assert code == 0, f"exit {code}:\n{out}"
    assert "patch reverted" in out, f"Expected revert message:\n{out}"


def test_exception_suppressor_jvm_stable():
    """No fatal error or hs_err after suppressor runs."""
    out, code = run(
        ["java", f"-agentpath:{_LIB}", f"-agentpath:{_INJ}", "-cp", _CP, "Demo"],
        timeout=90)
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]


def test_exception_suppressor_injector_only_fails():
    """Without the suppressor the victim receives the async exception and fails."""
    out, code = run(
        ["java", f"-agentpath:{_INJ}", "-cp", _CP, "Demo"],
        timeout=90)
    assert code != 0, f"injector-only run unexpectedly succeeded:\n{out}"
    assert not re.search(r"^DEMO-PASS$", out, re.M), out
    assert "DEMO-FAIL" in out, f"Expected DEMO-FAIL:\n{out}"


def test_exception_suppressor_suppressor_only_no_crash():
    """Suppressor loaded without the injector must not crash on a benign JVM run."""
    out, code = run(
        ["java", f"-agentpath:{_LIB}", "-cp", _CP, "Demo"],
        timeout=90)
    # Without the injector the victim completes normally (no exceptions to suppress,
    # so no DEMO-PASS either — the demo just times out successfully).
    assert code == 0, f"suppressor-only run crashed (exit {code}):\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    # Revert must still fire
    assert "patch reverted" in out, f"Expected revert even with no suppressions:\n{out}"


def test_exception_suppressor_double_load_stable(tmp_path):
    """Loading the suppressor twice causes the second instance to fail Agent_OnLoad
    (the first replaced the slot so the vtable scan finds no matching symbol).
    The JVM must report the failure cleanly and exit non-zero — it must NOT crash."""
    sleeper = tmp_path / "Sleeper.java"
    sleeper.write_text("public class Sleeper { public static void main(String[] a) throws Exception { Thread.sleep(500); System.out.println(\"SLEEPER-DONE\"); } }")
    out, code = run(["javac", "-d", str(tmp_path), str(sleeper)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(
        ["java", f"-agentpath:{_LIB}", f"-agentpath:{_LIB}", "-cp", str(tmp_path), "Sleeper"],
        cwd=str(tmp_path), timeout=60)
    # The JVM refuses to load because the second Agent_OnLoad returns JNI_ERR.
    # This must be a clean refusal (non-zero exit), NOT a crash.
    assert "A fatal error has been detected" not in out, \
        f"Double-load caused a crash instead of a clean refusal:\n{out[-2000:]}"
    assert "hs_err" not in out, out[-2000:]
    # Second instance must log the failure
    assert "vtable patch failed" in out or "agent library failed Agent_OnLoad" in out, \
        f"Expected clean failure message for second load:\n{out}"
