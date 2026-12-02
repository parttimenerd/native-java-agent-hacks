"""osr-detector."""
import re

from conftest import _run_agent_demo


def test_osr_detector_counts_osr_and_normal():
    out, code = _run_agent_demo("experiments/osr-detector", "OsrDemo",
                                extra_java=["-XX:+TieredCompilation"])
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(r"osr-detector: patched Compiler::compile_method", out), \
        f"C1 patch log missing:\n{out}"
    # OSR compiles observed (the long-running loop triggers OSR), named by method.
    m = re.search(r"\[osr-detector\] (\d+) OSR compilations", out)
    assert m and int(m.group(1)) >= 1, f"Expected >=1 OSR compilation:\n{out}"
    # At least one OSR entry names a Class::method and its bci.
    assert re.search(r"OSR\s+bci=\d+\s+C[12]\s+\S+::\S+", out), \
        f"Expected an 'OSR bci=N Class::method' entry:\n{out}"
    assert "patches reverted" in out, f"VMDeath revert missing:\n{out}"


def test_osr_detector_clean_jvm_no_crash():
    out, code = _run_agent_demo("experiments/osr-detector", "OsrDemo",
                                extra_java=["-XX:+TieredCompilation"])
    assert code == 0, f"exit {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]
    assert "OsrDemo done" in out, f"demo did not finish:\n{out}"
