"""thread-hider — comprehensive lifecycle, isolation, and stability tests."""
import os
import platform
import re
import subprocess

import pytest

from conftest import REPO, agent, lib_ext, run, jdk_major_version

_AGENT = agent("thread-hider")
_CP = f"{REPO}/thread-hider"


def test_thread_hider_hides_main():
    out, code = run([
        "java", f"-agentpath:{_AGENT}", "-cp", _CP, "ThreadHider",
    ])
    assert code == 0, f"thread-hider exited {code}:\n{out}"
    assert "getAllStackTraces: false" in out, \
        f"Expected main thread hidden from getAllStackTraces:\n{out}"


def test_thread_hider_show_restores_visibility():
    """After showCurrentThread() the thread must reappear in getAllStackTraces."""
    out, code = run([
        "java", f"-agentpath:{_AGENT}", "-cp", _CP, "ThreadHider",
    ])
    assert code == 0, f"exit {code}:\n{out}"
    # Demo calls show() and then checks again: "main thread in getAllStackTraces: true"
    assert "getAllStackTraces: true" in out, \
        f"Expected main thread visible again after show():\n{out}"


def test_thread_hider_ishidden_api():
    """isHidden() must return true while hidden and false before/after."""
    out, code = run([
        "java", f"-agentpath:{_AGENT}", "-cp", _CP, "ThreadHider",
    ])
    assert code == 0, f"exit {code}:\n{out}"
    assert "isHidden() = true" in out, \
        f"Expected isHidden()=true while hidden:\n{out}"
    assert "isHidden() = false" in out, \
        f"Expected isHidden()=false before/after hiding:\n{out}"


def test_thread_hider_reverts_on_vmdeath():
    """The VMDeath handler must run and log restoration; JVM exits cleanly."""
    out, code = run([
        "java", f"-agentpath:{_AGENT}", "-cp", _CP, "ThreadHider",
    ])
    assert code == 0, f"exit {code}:\n{out}"
    # VMDeath log: "VMDeath — N vtable(s) restored, M dead-thread patch copie(s) freed"
    assert "VMDeath" in out, f"Expected VMDeath log line:\n{out}"
    assert "vtable(s) restored" in out, f"Expected vtable restore count:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]


# ── Show-without-prior-hide is a no-op and must not crash ───────────────────

_SHOW_NOOP_SRC = """\
public class ShowNoop {
    public static void main(String[] a) throws Exception {
        // showCurrentThread() on a never-hidden thread must be a no-op.
        ThreadHider.showCurrentThread();
        ThreadHider.showCurrentThread();
        ThreadHider.showCurrentThread();
        System.out.println("SHOW-NOOP-PASS");
    }
}
"""


def test_thread_hider_show_without_hide_is_noop(tmp_path):
    src = tmp_path / "ShowNoop.java"
    src.write_text(_SHOW_NOOP_SRC)
    out, code = run(["javac", "-cp", _CP, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(
        ["java", f"-agentpath:{_AGENT}", "-cp", f"{tmp_path}:{_CP}", "ShowNoop"],
        cwd=str(tmp_path), timeout=60)
    assert code == 0, f"exit {code}:\n{out}"
    assert "SHOW-NOOP-PASS" in out, out
    assert "A fatal error has been detected" not in out, out[-2000:]


# ── Double-hide is idempotent ─────────────────────────────────────────────────

_DOUBLE_HIDE_SRC = """\
public class DoubleHide {
    public static void main(String[] a) throws Exception {
        ThreadHider.hideCurrentThread();
        ThreadHider.hideCurrentThread();   // must be idempotent
        boolean vis = java.util.Arrays.stream(
                java.lang.management.ManagementFactory.getThreadMXBean()
                        .getAllThreadIds())
                .anyMatch(id -> id == Thread.currentThread().getId());
        System.out.println("visible-after-double-hide=" + vis);
        ThreadHider.showCurrentThread();
        System.out.println("DOUBLE-HIDE-PASS");
    }
}
"""


def test_thread_hider_double_hide_idempotent(tmp_path):
    """Calling hideCurrentThread() twice must not corrupt state or crash."""
    src = tmp_path / "DoubleHide.java"
    src.write_text(_DOUBLE_HIDE_SRC)
    out, code = run(["javac", "-cp", _CP, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(
        ["java", f"-agentpath:{_AGENT}", "-cp", f"{tmp_path}:{_CP}", "DoubleHide"],
        cwd=str(tmp_path), timeout=60)
    assert code == 0, f"exit {code}:\n{out}"
    assert "DOUBLE-HIDE-PASS" in out, out
    assert "A fatal error has been detected" not in out, out[-2000:]


# ── Concurrent threads all hiding simultaneously ──────────────────────────────

_CONCURRENT_SRC = """\
import java.util.concurrent.*;
import java.util.*;
public class ConcurrentHide {
    public static void main(String[] a) throws Exception {
        int N = 8;
        CyclicBarrier bar = new CyclicBarrier(N + 1);
        Thread[] workers = new Thread[N];
        int[] visible = new int[N];
        for (int i = 0; i < N; i++) {
            final int idx = i;
            workers[i] = new Thread(() -> {
                try {
                    bar.await();   // start together
                    ThreadHider.hideCurrentThread();
                    // Check visibility after hiding
                    Map<Thread,?> traces = Thread.getAllStackTraces();
                    visible[idx] = traces.containsKey(Thread.currentThread()) ? 1 : 0;
                    ThreadHider.showCurrentThread();
                    bar.await();   // done
                } catch (Exception e) { throw new RuntimeException(e); }
            }, "concurrent-" + i);
            workers[i].start();
        }
        bar.await();  // release all workers
        bar.await();  // wait for all workers done
        int stillVisible = 0;
        for (int v : visible) stillVisible += v;
        System.out.println("CONCURRENT-HIDE: " + N + " threads hid, "
                           + stillVisible + " still visible (want 0)");
        for (Thread w : workers) w.join();
        if (stillVisible == 0) {
            System.out.println("CONCURRENT-HIDE-PASS");
        } else {
            System.out.println("CONCURRENT-HIDE-FAIL");
            System.exit(1);
        }
    }
}
"""


def test_thread_hider_concurrent_hide(tmp_path):
    """8 threads all calling hideCurrentThread() simultaneously must each
    disappear from getAllStackTraces() — no data race in the vptr copy-on-write."""
    src = tmp_path / "ConcurrentHide.java"
    src.write_text(_CONCURRENT_SRC)
    out, code = run(["javac", "-cp", _CP, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(
        ["java", f"-agentpath:{_AGENT}", "-cp", f"{tmp_path}:{_CP}", "ConcurrentHide"],
        cwd=str(tmp_path), timeout=120)
    assert code == 0, f"exit {code}:\n{out}"
    assert "CONCURRENT-HIDE-PASS" in out, out
    assert "A fatal error has been detected" not in out, out[-2000:]


# ── Hidden thread must NOT appear in jstack output ───────────────────────────

_GETALLTHREADS_SRC = """\
import java.lang.management.ManagementFactory;
public class GetAllThreadsCheck {
    public static void main(String[] a) throws Exception {
        Thread[] before = {null};
        // Start a named thread that hides itself, then checks visibility.
        Thread hidden = new Thread(() -> {
            ThreadHider.hideCurrentThread();
            // Check visibility via ThreadMXBean (backed by JVMTI GetAllThreads)
            long myId = Thread.currentThread().getId();
            boolean visible = false;
            for (long id : ManagementFactory.getThreadMXBean().getAllThreadIds()) {
                if (id == myId) { visible = true; break; }
            }
            System.out.println("HIDDEN-VISIBLE-VIA-MXBEAN=" + visible);
            // Also check getAllStackTraces
            boolean inTraces = Thread.getAllStackTraces().containsKey(Thread.currentThread());
            System.out.println("HIDDEN-VISIBLE-VIA-GETALLSTACKTRACES=" + inTraces);
            ThreadHider.showCurrentThread();
        }, "thread-hider-check-thread");
        hidden.setDaemon(true);
        hidden.start();
        hidden.join();
        System.out.println("CHECK-DONE");
    }
}
"""


def test_thread_hider_hidden_from_getallthreads(tmp_path):
    """A hidden thread must be invisible to ThreadMXBean.getAllThreadIds()
    and Thread.getAllStackTraces() — both are backed by JVMTI GetAllThreads."""
    src = tmp_path / "GetAllThreadsCheck.java"
    src.write_text(_GETALLTHREADS_SRC)
    out, code = run(["javac", "-cp", _CP, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    out, code = run(
        ["java", f"-agentpath:{_AGENT}", "-cp", f"{tmp_path}:{_CP}", "GetAllThreadsCheck"],
        cwd=str(tmp_path), timeout=60)
    assert code == 0, f"exit {code}:\n{out}"
    assert "CHECK-DONE" in out, f"test did not complete:\n{out}"
    assert "HIDDEN-VISIBLE-VIA-MXBEAN=false" in out, \
        f"Hidden thread still visible via ThreadMXBean:\n{out}"
    assert "HIDDEN-VISIBLE-VIA-GETALLSTACKTRACES=false" in out, \
        f"Hidden thread still visible via getAllStackTraces:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]




# ── Use-after-free regression (GuardMalloc) ──────────────────────────────────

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
    if jdk_major_version() >= 27:
        pytest.skip("-XX:-UseCompressedClassPointers removed in JDK 27+")
    src = tmp_path / "THReg.java"
    src.write_text(_TH_REG_SRC)
    out, code = run(["javac", "-cp", _CP, "-d", str(tmp_path), str(src)])
    assert code == 0, f"javac failed:\n{out}"
    env = dict(os.environ)
    env["DYLD_INSERT_LIBRARIES"] = "/usr/lib/libgmalloc.dylib"
    env["MallocScribble"] = "1"
    out, code = run(
        ["java", "-XX:-UseCompressedOops", "-XX:-UseCompressedClassPointers", "-Xmx512m",
         f"-agentpath:{_AGENT}", "-cp", f"{tmp_path}:{_CP}", "THReg"],
        timeout=300, env=env, cwd=str(tmp_path))
    assert code == 0, f"JVM crashed under GuardMalloc (exit {code}):\n{out}"
    assert "THREG-PASS" in out, f"demo did not complete:\n{out}"
    assert "dead-thread" in out, f"no dead-thread patches reported (expected for exiting victims):\n{out}"


# ── Targeted-name selection ───────────────────────────────────────────────────

def test_non_matching_target_hides_nothing_without_crash():
    out, code = run([
        "java", f"-agentpath:{_AGENT}=NoSuchThread", "-cp", _CP, "ThreadHider",
    ], timeout=90)
    assert code == 0, f"rc={code}:\n{out}"
    assert "auto-hide thread named 'NoSuchThread'" in out, \
        f"missing target scope:\n{out}"
    assert "A fatal error has been detected" not in out, out
