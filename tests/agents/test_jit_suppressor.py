"""jit-suppressor: JitSuppressor.suppress()/allow() keep methods out of the JIT.

Compilation is observed with -XX:+PrintCompilation: a suppressed method must
never show up as "JitProbe$Hot::<name>", the others must.
"""
import re
import subprocess

import pytest

from conftest import agent, agent_cp, assert_no_crash, run

_AGENT = agent("jit-suppressor")
_CP = agent_cp("jit-suppressor")

_SHUTDOWN = re.compile(
    r"VM shutting down \((\d+) method\(s\) marked not-compilable, (\d+) reverted\)")


def _run_demo():
    return run(["java", "-XX:+PrintCompilation", f"-agentpath:{_AGENT}", "-cp", _CP,
                "JitSuppressorDemo"], timeout=90)


def test_demo_api_and_shutdown_summary():
    out, code = _run_demo()
    assert code == 0, f"exit {code}:\n{out}"
    assert "suppressed: true" in out, out
    assert "re-allowed: true" in out, out
    assert "JitSuppressorDemo done" in out, out
    m = _SHUTDOWN.search(out)
    assert m and int(m.group(1)) > 0, f"missing shutdown summary:\n{out}"
    # The demo allow()s everything it suppressed: nothing is left to revert.
    assert int(m.group(2)) == 0, out
    assert_no_crash(out, code, "jit-suppressor demo")


# Hot.a / Hot.b are compiled within milliseconds unless suppressed. `mode`
# selects which API path is exercised.
_PROBE = r"""
public class JitProbe {
    static class Hot {
        static int a(int x) { return x * 31 + 7; }
        static int b(int x) { return x * 17 + 3; }
    }
    static long spin() {
        long s = 0;
        for (int i = 0; i < 300_000; i++) s += Hot.a(i) + Hot.b(i);
        return s;
    }
    public static void main(String[] args) throws Exception {
        switch (args[0]) {
            case "none" -> {}
            case "class" -> JitSuppressor.suppress("JitProbe$Hot");           // not loaded yet
            case "preloaded" -> { Hot.a(1); JitSuppressor.suppress("JitProbe$Hot"); }
            case "method" -> JitSuppressor.suppress("JitProbe$Hot", "a");
            case "allow" -> {
                JitSuppressor.suppress("JitProbe$Hot");
                spin();
                Thread.sleep(200);
                System.out.println("ALLOW");
                JitSuppressor.allow("JitProbe$Hot");
            }
            case "nulls" -> {
                for (Runnable r : new Runnable[] {
                        () -> JitSuppressor.suppress(null),
                        () -> JitSuppressor.suppress("JitProbe$Hot", null),
                        () -> JitSuppressor.allow(null),
                        () -> JitSuppressor.isSuppressed(null)}) {
                    try { r.run(); System.out.println("NO-NPE"); }
                    catch (NullPointerException e) { System.out.println("NPE"); }
                }
            }
            case "unknown" -> {
                JitSuppressor.suppress("no/such/Clazz");
                JitSuppressor.allow("no/such/Clazz");
                System.out.println("unknown suppressed=" + JitSuppressor.isSuppressed("no/such/Clazz"));
            }
        }
        long s = spin();
        Thread.sleep(300);  // let queued compilations finish and print
        System.out.println("DONE " + s + " suppressed=" + JitSuppressor.isSuppressed("JitProbe$Hot"));
    }
}
"""


@pytest.fixture(scope="module")
def probe_cp(tmp_path_factory):
    d = tmp_path_factory.mktemp("jitprobe")
    (d / "JitProbe.java").write_text(_PROBE)
    r = subprocess.run(["javac", "--release", "21", "-cp", _CP, "-d", str(d),
                        str(d / "JitProbe.java")], capture_output=True, text=True, timeout=120)
    assert r.returncode == 0, r.stderr
    return f"{d}:{_CP}"


def _probe(probe_cp, mode):
    # dontinline: once allow()ed, a/b must show up as their own compilations;
    # otherwise the JIT may inline them into the recompiled spin() instead and
    # PrintCompilation never lists them (flaky on JDK 27).
    out, code = run(["java", "-XX:+PrintCompilation", "-XX:CompileCommand=quiet",
                     "-XX:CompileCommand=dontinline,JitProbe$Hot::*", f"-agentpath:{_AGENT}",
                     "-cp", probe_cp, "JitProbe", mode], timeout=90)
    assert code == 0, f"{mode}: exit {code}:\n{out}"
    assert "DONE " in out, out
    assert_no_crash(out, code, mode)
    return out


def _compiled(out, method, after=None):
    """True if PrintCompilation shows JitProbe$Hot::<method> (after the marker)."""
    if after is not None:
        out = out.split(after, 1)[1]
    return re.search(rf"JitProbe\$Hot::{method} \(", out) is not None


def test_without_suppression_hot_methods_compile(probe_cp):
    out = _probe(probe_cp, "none")
    assert _compiled(out, "a") and _compiled(out, "b"), \
        f"control run: Hot.a/Hot.b should be JIT-compiled:\n{out[-3000:]}"


@pytest.mark.parametrize("mode", ["class", "preloaded"])
def test_class_suppression_blocks_every_method(probe_cp, mode):
    """`class`: suppressed before load (ClassPrepare path);
    `preloaded`: already loaded (FindClass path)."""
    out = _probe(probe_cp, mode)
    assert not _compiled(out, "a") and not _compiled(out, "b"), \
        f"a suppressed method was compiled:\n{out[-3000:]}"
    assert "suppressed=true" in out
    assert "marked not-compilable JitProbe$Hot.a" in out, out
    m = _SHUTDOWN.search(out)
    assert m and int(m.group(1)) == 3 and int(m.group(2)) == 3, \
        f"expected 3 marked (a, b, <init>) and 3 reverted at VMDeath:\n{out[-1500:]}"


def test_method_suppression_is_selective(probe_cp):
    out = _probe(probe_cp, "method")
    assert not _compiled(out, "a"), f"Hot.a was compiled:\n{out[-3000:]}"
    assert _compiled(out, "b"), f"Hot.b must still compile:\n{out[-3000:]}"
    assert "suppressed=false" in out, "method-level suppression is not class-level"


def test_allow_lets_the_jit_back_in(probe_cp):
    out = _probe(probe_cp, "allow")
    before, _, after = out.partition("ALLOW")
    assert not _compiled(before, "a"), f"compiled while suppressed:\n{before[-2000:]}"
    assert _compiled(after, "a") and _compiled(after, "b"), \
        f"allow() did not re-enable compilation:\n{after[-3000:]}"
    assert "re-allowed JitProbe$Hot (3 methods)" in out, out
    assert "suppressed=false" in out


def test_null_arguments_throw_npe(probe_cp):
    out = _probe(probe_cp, "nulls")
    assert out.count("NPE") == 4 and "NO-NPE" not in out, out


def test_unknown_class_is_harmless(probe_cp):
    out = _probe(probe_cp, "unknown")
    assert "unknown suppressed=false" in out, out
    assert "no/such/Clazz not loaded yet" in out, out


def test_without_agent_api_throws_unsatisfied_link(probe_cp):
    out, code = run(["java", "-cp", probe_cp, "JitProbe", "class"], timeout=60)
    assert code != 0 and "UnsatisfiedLinkError" in out, out
