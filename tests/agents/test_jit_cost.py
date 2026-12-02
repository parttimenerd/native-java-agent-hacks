"""jit-cost."""
import re

from conftest import _run_agent_demo


def test_jit_cost_patches_both_compilers_and_reports():
    out, code = _run_agent_demo(
        "experiments/jit-cost", "JitCostDemo",
        extra_java=["-XX:+TieredCompilation", "-XX:CompileThreshold=200"])
    assert code == 0, f"demo exited {code}:\n{out}"
    # Both tiers patched (distinct vtables).
    assert re.search(r"jit-cost: patched Compiler::compile_method", out), \
        f"C1 (Compiler) patch log missing:\n{out}"
    assert re.search(r"jit-cost: patched C2Compiler::compile_method", out), \
        f"C2 patch log missing:\n{out}"
    # Aggregate VMDeath report.
    m = re.search(r"\[jit-cost\] (\d+) compilations, ([\d.]+) ms total", out)
    assert m and int(m.group(1)) >= 1, f"Missing aggregate report:\n{out}"
    assert "patches reverted" in out, f"VMDeath revert missing:\n{out}"


def test_jit_cost_top_report_names_a_method():
    out, code = _run_agent_demo(
        "experiments/jit-cost", "JitCostDemo",
        extra_java=["-XX:+TieredCompilation", "-XX:CompileThreshold=200"])
    assert code == 0, f"demo exited {code}:\n{out}"
    # Slowest-compiles table must name at least one Java method (Class::method).
    assert "[jit-cost] slowest compiles" in out, f"Missing slowest table:\n{out}"
    assert re.search(r"\d+\.\d+ ms\s+C[12]\s+\S+::\S+", out), \
        f"Expected a ranked 'N.N ms  C1|C2  Class::method' line:\n{out}"


def test_jit_cost_clean_jvm_no_crash():
    out, code = _run_agent_demo(
        "experiments/jit-cost", "JitCostDemo",
        extra_java=["-XX:+TieredCompilation", "-XX:CompileThreshold=200"])
    assert code == 0, f"exit {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]
    assert "JitCostDemo done" in out, f"demo did not finish:\n{out}"
