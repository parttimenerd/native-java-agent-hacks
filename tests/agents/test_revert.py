"""Universal revert-on-VMDeath proof for every dispatch-patching agent (rule 6)."""
import re

import pytest

from conftest import REPO, agent, assert_no_crash, run

# ── Universal: every dispatch-patching agent visibly reverts on VMDeath ─────
# Exempt: vmstructs-probe (pure introspection, installs nothing),
#         jit-suppressor (sets per-method bits only — sees a separate test),
#         npe-stub mode 2 (documented crash demo).

REVERT_CASES = [
    ("gc-toggle",                          r"gc-toggle: [1-9]\d* patches reverted"),
    ("hello-patch",                        r"hello-patch: reverted after [1-9]\d* name\(\) calls"),
    ("interrupt-suppressor",               r"interrupt-suppressor: reverted after [1-9]\d* interrupt\(\) calls suppressed"),
    ("thread-hider",                       r"VMDeath — \d+ vtable\(s\) restored"),
    ("thread-namer",                       r"thread-namer: \d+ instance vtable\(s\) restored"),
    # tty-capture runs its make test with =quiet (marker suppressed) — its
    # revert proof lives in test_tty_capture_gz_contains_real_tty_output.
    ("safepoint-logger",                   r"safepoint-logger: patches reverted"),
    ("experiments/method-call-counter",                r"method-call-counter: reverted [1-9]\d* Method\* patch"),
    ("experiments/handshake-watch",                    r"handshake-watch: patches reverted"),
    ("experiments/allocation-tracker",                 r"allocation-tracker: [12] patches reverted"),
    ("experiments/jit-cost",                           r"jit-cost: patches reverted"),
    ("experiments/osr-detector",                       r"osr-detector: patches reverted"),
    ("experiments/metaspace-grow-shrink-watch",        r"metaspace-grow-shrink-watch: patches reverted"),
    ("experiments/heap-watermark-hooks",               r"heap-watermark-hooks: [1-9]\d* GC checks, [1-9]\d* hook firings"),
    ("experiments/suspend-immunity",       r"suspend-immunity: patch reverted on VMDeath"),
    ("experiments/intrinsic-killer",       r"intrinsic-killer: patch reverted on VMDeath \([1-9]\d* intrinsics denied"),
    ("experiments/dcmd-policy",            r"dcmd-policy: reverted all patches on VMDeath"),
    ("experiments/system-gc-interceptor",  r"system-gc-interceptor: reverted patches on VMDeath \(system=[1-9]"),
    ("experiments/structured-jvm-log-bridge", r"structured-jvm-log-bridge: reverted on VMDeath \(seen=[1-9]"),
    ("experiments/heap-dumper-sanitizer",  r"heap-dumper-sanitizer: reverted on VMDeath"),
    ("experiments/jfr-throttle-override",  r"jfr-throttle-override: [1-9]\d* window boundaries intercepted; patch reverted"),
    # jfr-gz-writer uses InlinePatch (always present) + optional VtablePatch
    # for JFR safepoint ops (class names differ on JDK 21 so vtable hooks fail).
    # Either revert marker is acceptable.
    ("experiments/jfr-gz-writer",          r"VtablePatch: reverted|jfr-gz-writer: uninstalled"),
    ("experiments/jit-logger",             r"jit-logger: [1-9]\d* compilations observed; patch reverted"),
    ("experiments/memory-pool-faker",      r"memory-pool-faker: [1-9]\d* get_memory_usage calls intercepted; patch reverted"),
    ("experiments/thread-dump-spy",        r"thread-dump-spy: [1-9]\d* thread dump\(s\) observed; patch reverted"),
    ("experiments/exception-suppressor",   r"exception-suppressor: [1-9]\d* exception\(s\) suppressed; patch reverted"),
]


@pytest.mark.parametrize("agent_dir, marker", REVERT_CASES)
def test_every_patch_agent_reverts_on_vmdeath(agent_dir, marker):
    """make test must exit 0 AND print the agent's VMDeath revert marker with
    non-zero activity — proof the JVM is left unmodified (rule 6)."""
    out, code = run(["make", "-C", f"{REPO}/{agent_dir}", "test"], timeout=420)
    assert code == 0, f"{agent_dir} make test failed:\n{out}"
    if "SKIP-ARCH:" in out:
        pytest.skip(f"{agent_dir}: agent disabled on this architecture")
    assert re.search(marker, out), \
        f"{agent_dir}: missing non-zero VMDeath revert marker /{marker}/:\n{out}"


# ── Double-load: loading the same agent twice must never crash the JVM ─────
# The second Agent_OnLoad re-runs setup against an already-patched JVM (a stale
# symbol may fail lookup, or two hook instances may chain). Either clean
# chaining (rc 0) or a clean refusal (rc 1) is acceptable — a fatal error is
# the only unacceptable outcome. vmstructs-probe is omitted (pure introspection,
# installs nothing, so double-load is trivially safe).

DOUBLE_LOAD_AGENTS = [
    "gc-toggle", "hello-patch", "thread-hider", "thread-namer", "safepoint-logger",
    "experiments/method-call-counter", "experiments/handshake-watch", "experiments/jit-cost", "experiments/osr-detector",
    "experiments/metaspace-grow-shrink-watch", "experiments/allocation-tracker",
    "experiments/suspend-immunity", "experiments/intrinsic-killer",
    "experiments/dcmd-policy", "experiments/system-gc-interceptor",
    "experiments/structured-jvm-log-bridge", "experiments/heap-dumper-sanitizer",
    "experiments/jfr-throttle-override", "experiments/jfr-gz-writer",
    "experiments/jit-logger", "experiments/memory-pool-faker",
    "experiments/thread-dump-spy", "experiments/exception-suppressor",
]


@pytest.mark.parametrize("agent_dir", DOUBLE_LOAD_AGENTS)
def test_agent_survives_double_load(agent_dir):
    """Loading an agent twice must leave the JVM alive: the second instance
    either chains onto the first (rc 0) or refuses cleanly (rc 1)."""
    lib = agent(agent_dir)
    out, code = run(["java", "-XX:+UseG1GC", f"-agentpath:{lib}", f"-agentpath:{lib}", "-version"],
                    timeout=60)
    assert_no_crash(out, code, f"{agent_dir} double-load")


# ── Lightweight load markers: the patch installs under a bare `java -version` ─
# Each marker is the agent's own Agent_OnLoad log line (distinct from the
# VMDeath revert marker proven by make test). Only agents that log under a bare
# `-version` are listed; agents whose patch installs lazily (thread-hider,
# method-call-counter, structured-jvm-log-bridge, jfr-gz-writer) or need
# compilations/GC (jit-logger, thread-dump-spy, heap_watermark_hooks) are
# exercised by their own modules instead.

LOAD_MARKERS = [
    ("gc-toggle",                          "G1CollectedHeap vtable patched"),
    ("hello-patch",                        "G1CollectedHeap::name() patched"),
    ("thread-namer",                       "patched 'main'"),
    ("safepoint-logger",                   "patched doit_prologue+doit_epilogue"),
    ("experiments/allocation-tracker",                 "successfully patched G1CollectedHeap"),
    ("experiments/handshake-watch",                    "handshake-watch: patched VM_HandshakeAllThreads::doit"),
    ("experiments/jit-cost",                           "jit-cost: patched Compiler::compile_method (C1)"),
    ("experiments/osr-detector",                       "osr-detector: patched Compiler::compile_method (C1)"),
    ("experiments/metaspace-grow-shrink-watch",        "metaspace-grow-shrink-watch: patched MetaspaceGC::compute_new_size"),
    ("experiments/suspend-immunity",       "SuspendThreadHandshake::do_thread patched"),
    ("experiments/dcmd-policy",            "dcmd-policy"),
    ("experiments/system-gc-interceptor",  "patched java/lang/System.gc"),
    ("experiments/heap-dumper-sanitizer",  "patched VM_HeapDumper::doit"),
    ("experiments/jfr-throttle-override",  "JfrEventThrottler::next_window_params patched"),
    ("experiments/exception-suppressor",   "AsyncExceptionHandshake::do_thread patched"),
]


@pytest.mark.parametrize("agent_dir, marker", LOAD_MARKERS)
def test_agent_loads_cleanly_on_version(agent_dir, marker):
    """`-version` does no work, so this isolates the load path itself: the
    agent's patch must install cleanly and print its marker."""
    lib = agent(agent_dir)
    # Several agents hook G1CollectedHeap and refuse cleanly under another
    # collector; pin G1 so small machines (where ergonomics pick Serial) agree.
    out, code = run(["java", "-XX:+UseG1GC", f"-agentpath:{lib}", "-version"], timeout=60)
    assert code == 0, f"{agent_dir} -version exited {code}:\n{out}"
    assert marker in out, f"{agent_dir} missing load marker '{marker}':\n{out}"
