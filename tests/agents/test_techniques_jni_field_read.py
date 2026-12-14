"""techniques/jni-field-read — JNI field read (Thread.eetop) and write (Thread.name)."""
import re

import pytest

from conftest import REPO, agent, agent_cp, assert_no_crash, run

DIR = "techniques/jni-field-read"


@pytest.fixture(scope="module", autouse=True)
def built():
    out, code = run(["make", "-C", f"{REPO}/{DIR}", "all"])
    assert code == 0, f"jni-field-read build failed:\n{out}"


@pytest.fixture(scope="module")
def agent_run():
    return run(["java", f"-agentpath:{agent(DIR)}", "-cp", agent_cp(DIR), "Demo"])


def test_demo_passes_with_agent(agent_run):
    out, code = agent_run
    assert code == 0, f"exit {code}:\n{out}"
    assert "DEMO-PASS" in out, out
    assert_no_crash(out, code, "jni-field-read")


def test_eetop_read_yields_plausible_javathread_pointer(agent_run):
    out, _ = agent_run
    m = re.search(r"JavaThread\* \(native\) of main thread: (0x[0-9a-fA-F]+)", out)
    assert m, out
    ptr = int(m.group(1), 16)
    assert ptr != 0 and ptr % 8 == 0, f"implausible JavaThread* {m.group(1)}:\n{out}"
    assert "eetop is non-null and 8-byte aligned: PASS" in out, out


def test_name_write_is_visible_to_java(agent_run):
    out, _ = agent_run
    assert "Thread.name: 'main' -> 'jni-field-write'" in out, out
    assert "Demo: main thread name = jni-field-write" in out, out


def test_vmdeath_restores_original_name_after_main(agent_run):
    out, _ = agent_run
    marker = "VMDeath: restored Thread.name to 'main'"
    assert marker in out, out
    assert out.index("DEMO-PASS") < out.index(marker), out


def test_demo_fails_without_agent():
    """Demo.java really checks the write: without the agent the name is 'main'
    and it exits 1, so a passing run above cannot be a false positive."""
    out, code = run(["java", "-cp", agent_cp(DIR), "Demo"])
    assert code == 1, f"expected exit 1 without the agent, got {code}:\n{out}"
    assert "DEMO-FAIL" in out and "main thread name = main" in out, out


def test_make_check_prints_pass():
    out, code = run(["make", "-s", "-C", f"{REPO}/{DIR}", "check"], timeout=120)
    assert code == 0, out
    assert "PASS: jni-field-read" in out, out
