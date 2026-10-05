"""thread-hider."""
import os
import platform

import pytest

from conftest import REPO, agent, run

def test_thread_hider_hides_main():
    out, code = run([
        "java", f"-agentpath:{REPO}/thread-hider/libthread_hider.dylib",
        "-cp", f"{REPO}/thread-hider", "ThreadHider",
    ])
    assert code == 0, f"thread-hider exited {code}:\n{out}"
    # Demo prints "main thread in getAllStackTraces: false" when hidden
    assert "getAllStackTraces: false" in out, \
        f"Expected main thread hidden from getAllStackTraces:\n{out}"


_TH_REG_SRC = """\
public class THReg {
    public static void main(String[] args) throws Exception {
        for (int i = 0; i < 8; i++) {
            final boolean[] done = {false};
            Thread v = new Thread(() -> { ThreadHider.hideCurrentThread(); done[0] = true; },
                                  "victim-" + i);
            v.start();
            while (!done[0]) Thread.sleep(1);
            v.join();
        }
        System.out.println("THREG-PASS");
    }
}
"""


def test_thread_hider_no_use_after_free_at_vmdeath(tmp_path):
    """Round-7 regression: patches on threads whose ThreadEnd event was missed
    survived to VMDeath, where InstanceVtablePatch::revert() wrote the original
    vptr into already-freed JavaThread objects. GuardMalloc unmaps freed chunks,
    turning that use-after-free write into a deterministic SIGSEGV."""
    if platform.system() != "Darwin" or not os.path.exists("/usr/lib/libgmalloc.dylib"):
        pytest.skip("GuardMalloc regression test is macOS-only")
    src = tmp_path / "THReg.java"
    src.write_text(_TH_REG_SRC)
    out, code = run(["javac", "-cp", f"{REPO}/thread-hider", "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    env = dict(os.environ)
    env["DYLD_INSERT_LIBRARIES"] = "/usr/lib/libgmalloc.dylib"
    env["MallocScribble"] = "1"
    out, code = run(
        ["java", "-XX:-UseCompressedOops", "-XX:-UseCompressedClassPointers", "-Xmx512m",
         f"-agentpath:{agent('thread-hider')}", "-cp", f"{tmp_path}:{REPO}/thread-hider",
         "THReg"],
        timeout=300, env=env, cwd=str(tmp_path))
    assert code == 0, f"JVM crashed under GuardMalloc (exit {code}):\n{out}"
    assert "THREG-PASS" in out, f"demo did not complete:\n{out}"
    assert "dead-thread" in out, f"no dead-thread patches reported (expected for exiting victims):\n{out}"


# ── targeted-name selection: an optional thread-name argument scopes hiding ──
# A name that matches nothing must leave all threads visible without crashing.

def test_non_matching_target_hides_nothing_without_crash():
    out, code = run([
        "java", f"-agentpath:{agent('thread-hider')}=NoSuchThread",
        "-cp", f"{REPO}/thread-hider", "ThreadHider",
    ], timeout=90)
    assert code == 0, f"rc={code}:\n{out}"
    assert "auto-hide thread named 'NoSuchThread'" in out, \
        f"missing target scope:\n{out}"
    assert "A fatal error has been detected" not in out, out
