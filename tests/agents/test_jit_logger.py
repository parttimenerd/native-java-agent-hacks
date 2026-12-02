"""experiments/jit-logger."""
import re

from conftest import _run_agent_demo

def test_jit_logger_sees_c2_compilations():
    out, code = _run_agent_demo(
        "experiments/jit-logger", "Demo",
        extra_java=["-XX:+TieredCompilation", "-XX:CompileThreshold=100"])
    assert code == 0, f"demo exited {code}:\n{out}"
    assert re.search(r"jit-logger: C2Compiler::compile_method patched at slot \d+", out), \
        f"Missing patch log:\n{out}"
    assert re.search(r"#\d+\s+bci=\d+", out), \
        f"Expected at least one compilation entry:\n{out}"
    m = re.search(r"(\d+) compilations observed; patch reverted", out)
    assert m and int(m.group(1)) >= 1, f"Missing compile counter:\n{out}"
