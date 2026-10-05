"""experiments/thread-dump-spy."""
import re

from conftest import _run_agent_demo

def test_thread_dump_spy_observes_dumps():
    out, code = _run_agent_demo("experiments/thread-dump-spy", "Demo")
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "patched doit() on 3 concrete op classes" in out, f"Missing patch log:\n{out}"
    # ThreadMXBean path must hit VM_ThreadDump; the jcmd Thread.print the demo
    # runs must hit VM_PrintThreads + VM_FindDeadlocks (JDK 24+ redesign).
    assert re.search(r"VM_ThreadDump::doit\(\) #\d+", out), \
        f"Expected the ThreadMXBean path to fire:\n{out}"
    assert re.search(r"VM_PrintThreads::doit\(\) #\d+", out), \
        f"Expected jcmd Thread.print to fire (would be silently inert pre-round-5):\n{out}"
    assert re.search(r"VM_FindDeadlocks::doit\(\) #\d+", out), \
        f"Expected the deadlock scan to fire:\n{out}"
    m = re.search(r"(\d+) thread dump\(s\) observed; patch reverted", out)
    assert m and int(m.group(1)) >= 4, f"Expected >=4 observed ops (2 MXBean + dcmd pair):\n{out}"
    assert "Demo done." in out, out
