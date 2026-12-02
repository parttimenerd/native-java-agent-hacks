"""thread-namer."""
import re

from conftest import REPO, agent, lib_ext, run

def test_thread_namer_produces_names():
    out, code = run([
        "java", f"-agentpath:{REPO}/thread-namer/libthread_namer.{lib_ext()}",
        "-cp", f"{REPO}/thread-namer", "ThreadNamer",
    ])
    assert code == 0, f"thread-namer exited {code}:\n{out}"
    # Agent patches C++ vtable (Layer 1) and Java Thread.name field (Layer 2)
    assert "patched" in out, \
        f"Expected '[hotpatch] patched' lines in output:\n{out}"
    # Thread.getName() must return random adjective-noun names (Layer 2 visible in demo output)
    import re
    assert re.search(r'\w+-\w+', out), \
        f"Expected adjective-noun names in Thread.getName() output:\n{out}"


def test_thread_namer_produces_distinct_adjective_noun_names():
    out, code = run([
        "java", f"-agentpath:{agent('thread-namer')}",
        "-cp", f"{REPO}/thread-namer", "ThreadNamer",
    ], timeout=90)
    assert code == 0, f"thread-namer exited {code}:\n{out}"
    names = set(re.findall(r"→ ([a-z]+-[a-z]+)\s*$", out, re.M))
    assert len(names) >= 4, \
        f"Expected >= 4 distinct adjective-noun thread names, got {names}:\n{out}"


# ── targeted-name selection: an optional thread-name argument scopes renaming ─
# With =main only the main thread is renamed; a name that matches nothing must
# leave all threads untouched without crashing.

def test_target_main_renames_only_main():
    out, code = run([
        "java", f"-agentpath:{agent('thread-namer')}=main",
        "-cp", f"{REPO}/thread-namer", "ThreadNamer",
    ], timeout=90)
    assert code == 0, f"rc={code}:\n{out}"
    assert "loaded (target=main)" in out, f"missing target scope:\n{out}"
    assert "patched 'main'" in out, f"main thread not renamed:\n{out}"


def test_non_matching_target_renames_nothing_without_crash():
    out, code = run([
        "java", f"-agentpath:{agent('thread-namer')}=NoSuchThread",
        "-cp", f"{REPO}/thread-namer", "ThreadNamer",
    ], timeout=90)
    assert code == 0, f"rc={code}:\n{out}"
    assert "loaded (target=NoSuchThread)" in out, f"missing target scope:\n{out}"
    assert "patched '" not in out, f"no thread should be renamed:\n{out}"


def test_target_name_containing_log_keyword_is_not_dropped():
    """Regression: a target thread name that merely *contains* a log keyword
    ('quiet'/'verbose'/'trace') must still be honoured as a target — the option
    parser must match log keywords as whole words, not substrings. Previously
    '=quiet-worker' was silently dropped and ALL threads got renamed."""
    out, code = run([
        "java", f"-agentpath:{agent('thread-namer')}=quiet-worker",
        "-cp", f"{REPO}/thread-namer", "ThreadNamer",
    ], timeout=90)
    assert code == 0, f"rc={code}:\n{out}"
    # Behavioural assertion (the 'loaded (target=...)' INFO line is itself
    # suppressed here because 'quiet-worker' contains 'quiet', setting log level
    # 0): the target filter is honoured, so 'quiet-worker' matches nothing and
    # the demo worker threads keep their original names instead of all being
    # renamed to random adjective-noun pairs.
    assert "worker-0" in out and "worker-1" in out, \
        f"worker threads renamed — target 'quiet-worker' was dropped (keyword substring bug):\n{out}"
    assert "patched '" not in out, \
        f"'quiet-worker' matches nothing, so no thread should be renamed:\n{out}"
