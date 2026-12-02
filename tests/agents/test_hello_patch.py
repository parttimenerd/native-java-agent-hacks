"""hello-patch — InstanceVtablePatch demo on G1CollectedHeap::name()."""
from conftest import REPO, agent, run, _run_agent_demo


def test_hello_patch_name_replaced():
    """The agent must intercept name() and return '[patched] G1'."""
    out, code = _run_agent_demo("hello-patch", "HelloPatch")
    assert code == 0, f"hello-patch exited {code}:\n{out}"
    assert "[patched] G1" in out, f"Expected '[patched] G1' in output:\n{out}"


def test_hello_patch_reverts_on_vmdeath():
    """The agent must log 'reverted after N name() calls' on VMDeath."""
    import re
    out, code = _run_agent_demo("hello-patch", "HelloPatch")
    assert code == 0, f"hello-patch exited {code}:\n{out}"
    assert re.search(r"reverted after [1-9][0-9]* name\(\) calls", out), \
        f"Expected 'reverted after N name() calls':\n{out}"


def test_hello_patch_jvm_stable():
    """No fatal crash logs after the patch."""
    out, code = _run_agent_demo("hello-patch", "HelloPatch")
    assert "A fatal error has been detected" not in out, f"JVM crashed:\n{out}"
    assert "hs_err" not in out, f"hs_err written:\n{out}"
