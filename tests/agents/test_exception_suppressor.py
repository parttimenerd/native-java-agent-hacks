"""experiments/exception-suppressor."""
import re

from conftest import REPO, lib_ext, run

def test_exception_suppressor_suppresses_async_exception():
    """Injector throws an async exception at main(); suppressor must swallow it."""
    d = "experiments/exception-suppressor"
    out, code = run([
        "java",
        f"-agentpath:{REPO}/{d}/libexception_suppressor.{lib_ext()}",
        f"-agentpath:{REPO}/{d}/libinjector.{lib_ext()}",
        "-cp", f"{REPO}/{d}", "Demo",
    ], timeout=90)
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "DEMO-PASS" in out, f"Suppression failed:\n{out}"
    # All 5 injected exception types must be intercepted, and the patch reverted.
    assert "5 exception(s) suppressed; patch reverted" in out, out


def test_exception_suppressor_injector_only_fails():
    d = "experiments/exception-suppressor"
    out, code = run([
        "java", f"-agentpath:{REPO}/{d}/libinjector.{lib_ext()}",
        "-cp", f"{REPO}/{d}", "Demo",
    ], timeout=90)
    assert code != 0, f"injector-only run unexpectedly succeeded:\n{out}"
    # The intro text mentions DEMO-PASS as guidance; no standalone PASS line.
    assert not re.search(r"^DEMO-PASS$", out, re.M), out
    assert "DEMO-FAIL" in out, f"Expected DEMO-FAIL:\n{out}"
