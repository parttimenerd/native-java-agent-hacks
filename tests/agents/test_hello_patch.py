"""hello-patch — InstanceVtablePatch demo on G1CollectedHeap::name()."""
import re

import pytest

from conftest import REPO, _gc_supported, _run_agent_demo, assert_no_crash, run

# The agent only patches a G1 heap; pin it (small machines default to Serial).
G1 = ["-XX:+UseG1GC"]


@pytest.fixture(scope="module", autouse=True)
def built():
    out, code = run(["make", "-C", f"{REPO}/hello-patch", "all"])
    assert code == 0, f"hello-patch build failed:\n{out}"


@pytest.fixture(scope="module")
def g1_run():
    return _run_agent_demo("hello-patch", "HelloPatch", extra_java=G1)


def test_hello_patch_name_replaced(g1_run):
    """name(), called through the heap object's live vptr, returns '[patched] G1'."""
    out, code = g1_run
    assert code == 0, f"hello-patch exited {code}:\n{out}"
    assert "heap->name() now returns '[patched] G1'" in out, out
    assert "HELLO-PATCH-DONE" in out, out


def test_hello_patch_reverts_on_vmdeath(g1_run):
    """The agent must log 'reverted after N name() calls' (N >= 1) after main ends."""
    out, _ = g1_run
    m = re.search(r"reverted after ([1-9][0-9]*) name\(\) calls", out)
    assert m, f"Expected 'reverted after N name() calls':\n{out}"
    assert out.index("HELLO-PATCH-DONE") < m.start(), out


def test_hello_patch_jvm_stable(g1_run):
    """A full GC with the patched heap object must not crash the JVM."""
    out, code = g1_run
    assert_no_crash(out, code, "hello-patch")


def test_hello_patch_refuses_non_g1_heap():
    """With another collector the heap is not a G1CollectedHeap: the agent must
    say so and install nothing (no patched name, nothing to revert)."""
    if not _gc_supported(["-XX:+UseSerialGC"]):
        pytest.skip("Serial GC not available in this JVM")
    out, code = _run_agent_demo("hello-patch", "HelloPatch", extra_java=["-XX:+UseSerialGC"])
    assert code == 0, f"hello-patch exited {code}:\n{out}"
    assert "heap is not a G1CollectedHeap" in out, out
    assert "[patched]" not in out, out
    assert "reverted after" not in out, out
    assert "HELLO-PATCH-DONE" in out, out


def test_hello_patch_quiet_option_suppresses_info():
    """=quiet leaves only errors: the demo still runs, no info lines are logged."""
    out, code = _run_agent_demo("hello-patch", "HelloPatch", extra_java=G1, agent_opts="=quiet")
    assert code == 0, f"hello-patch exited {code}:\n{out}"
    assert "HELLO-PATCH-DONE" in out, out
    assert "[hotpatch]" not in out, out


def test_vtable_demo_patches_one_instance_only():
    """Standalone vtable_demo: fido is patched, rex is not, RTTI survives, revert works."""
    out, code = run([f"{REPO}/hello-patch/build/vtable_demo"], timeout=30)
    assert code == 0, f"vtable_demo exited {code}:\n{out}"
    assert "PASS: vtable_demo" in out, out
    patched = out.split("=== AFTER PATCH (fido only) ===", 1)[1].split("=== AFTER REVERT ===")[0]
    assert re.search(r"\[fido \(patched\)\s*\] name\(\)='\[patched\] Dog'", patched), out
    assert re.search(r"\[rex \(unchanged\)\s*\] name\(\)='Dog'", patched), out
    assert "typeid(fido) is still Dog (RTTI word copied): yes" in patched, out
    reverted = out.split("=== AFTER REVERT ===", 1)[1]
    assert "[patched]" not in reverted, out
