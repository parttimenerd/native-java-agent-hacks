"""handshake-watch."""
import re

from conftest import REPO, run, agent

# JFR drives all-threads handshakes (sampler + periodic tasks).  Route the JFR
# repository + recording into a tmp dir so no hotspot-pid-*.jfr lands in the
# repo cwd.
def _run_demo(tmp_path):
    repo = tmp_path / "jfrrepo"
    repo.mkdir(exist_ok=True)
    lib = agent("experiments/handshake-watch")
    cp = f"{REPO}/experiments/handshake-watch"
    return run([
        "java",
        f"-XX:FlightRecorderOptions=repository={repo}",
        f"-XX:StartFlightRecording=duration=3s,filename={repo}/rec.jfr",
        f"-agentpath:{lib}",
        "-cp", cp, "HandshakeDemo",
    ], timeout=90)


def test_handshake_watch_patches_and_reports(tmp_path):
    out, code = _run_demo(tmp_path)
    assert code == 0, f"demo exited {code}:\n{out}"
    assert "handshake-watch: patched VM_HandshakeAllThreads::doit" in out, \
        f"patch log missing:\n{out}"
    assert re.search(r"\[handshake-watch\] \d+ all-threads handshakes", out), \
        f"Missing handshake count report:\n{out}"
    assert "patches reverted" in out, f"VMDeath revert missing:\n{out}"


def test_handshake_watch_clean_jvm_no_crash(tmp_path):
    out, code = _run_demo(tmp_path)
    assert code == 0, f"exit {code}:\n{out}"
    assert "A fatal error has been detected" not in out, out[-2000:]
    assert "hs_err" not in out, out[-2000:]
    assert "HandshakeDemo done" in out, f"demo did not finish:\n{out}"
