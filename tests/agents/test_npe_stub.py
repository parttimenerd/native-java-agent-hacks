"""npe-stub: NPE hijack modes 0 (interpreter stub swap) and 1 (klass surgery),
plus the safepoint_hijack companion (sp0 observe, sp1 trigger, sp2 poll swap).
NPE mode 2 is a deliberate crash demo and is never exercised by the suite."""
import os
import re

import pytest

from conftest import agent, agent_cp, jdk_major_version, _gc_supported, run

# Agents build into npe-stub/build/; agent(..., lib=...) selects the per-mode
# library, agent_cp resolves the compiled-demo classpath.
_CP = agent_cp("npe-stub")
MODE0 = agent("npe-stub", lib="npe_hijack_mode0")
MODE1 = agent("npe-stub", lib="npe_hijack_mode1")
# Mode 1 rewrites the narrowKlass bits that only exist in the markWord with
# compact object headers (JEP 450): default-on from JDK 26, opt-in on JDK 25.
COH = "-XX:+UseCompactObjectHeaders"

# Mode 1 uses JEP 450 compact object headers (klass in markWord bits [63:42]),
# which were introduced in JDK 25.  On JDK < 25 the klass is in a separate
# word and klass_bits will always read as 0, so the fail-closed guard keeps
# the surgery disabled and the NPE is never translated.
_needs_compact_headers = pytest.mark.skipif(
    jdk_major_version() < 25,
    reason="npe-stub mode 1 requires JDK 25+ compact object headers (JEP 450)"
)

def test_npe_mode0_builds():
    """npe-stub mode 0 builds; runtime behavior is JVM-version-specific."""
    assert os.path.exists(MODE0), \
        "mode-0 library not found — run make -C npe-stub all"


def test_npe_mode1_builds():
    """npe-stub mode 1 builds; runtime behavior is JVM-version-specific."""
    assert os.path.exists(MODE1), \
        "mode-1 library not found — run make -C npe-stub all"


def test_npe_stub_mode0_translates_under_interpreter():
    """Mode 0 (interpreter stub-pointer swap): under -Xint a null-receiver
    field access must resurface as ArithmeticException. The stub pointer is in
    libjvm's data segment, so this exercises the symbol scan + raw-pointer swap
    end to end. (Without -Xint a JIT-compiled call site would bypass the stub.)"""
    out, code = run([
        "java", "-Xint", f"-agentpath:{MODE0}", "-cp", _CP, "TestNPE", "0",
    ], timeout=60)
    assert code == 0, f"mode 0 run exited {code}:\n{out}"
    assert "MODE 0 installed" in out, \
        f"mode 0 did not install its stub swap:\n{out}"
    assert "Caught ArithmeticException" in out, \
        f"interpreted NPE was not translated to ArithmeticException:\n{out}"
    assert "A fatal error has been detected" not in out, out


def test_npe_stub_mode0_reverts_on_vmdeath():
    """On VMDeath mode 0 must restore the original NPE stub pointer."""
    out, code = run([
        "java", "-Xint", f"-agentpath:{MODE0}", "-cp", _CP, "TestNPE", "0",
    ], timeout=60)
    assert code == 0, f"mode 0 run exited {code}:\n{out}"
    assert "NPE entry restored" in out, \
        f"mode 0 did not log the VMDeath revert:\n{out}"


def test_npe_stub_mode0_scope_only_faulting_npes(tmp_path):
    """Mode 0 only reaches NPEs the interpreter raises from a *faulting* null
    dereference (they resume at _throw_NullPointerException_entry). Documented
    negative cases (TestNPEExplicit.java): an explicit `throw new
    NullPointerException()` is a real NPE object that never touches the stub,
    and a genuine `/ by zero` is ArithmeticException regardless."""
    out, code = run([
        "java", "-Xint", f"-agentpath:{MODE0}", "-cp", _CP, "TestNPEExplicit",
    ], timeout=60, cwd=tmp_path)
    assert code == 0, f"TestNPEExplicit exited {code}:\n{out}"
    assert "getfield: java.lang.ArithmeticException" in out, \
        f"faulting field-load NPE was not translated:\n{out}"
    assert "explicit: java.lang.NullPointerException" in out, \
        f"explicit throw must stay an NPE (never reaches the stub):\n{out}"
    assert "divzero: java.lang.ArithmeticException" in out, out
    assert "TestNPEExplicit done" in out, out
    if jdk_major_version() >= 26:
        # JDK 26+ null-checks the invokevirtual receiver explicitly and throws
        # without the stub; older JVMs may route it through the stub instead.
        assert "invoke: java.lang.NullPointerException" in out, \
            f"invokevirtual-on-null path changed — update TestNPEExplicit docs:\n{out}"


def test_npe_stub_explicit_probe_without_agent_is_all_npe(tmp_path):
    """Baseline for the scope probe: with no agent every null case is a plain
    NullPointerException — so the getfield translation above is the agent's."""
    out, code = run(["java", "-Xint", "-cp", _CP, "TestNPEExplicit"],
                    timeout=60, cwd=tmp_path)
    assert code == 0, out
    for case in ("getfield", "explicit", "invoke"):
        assert f"{case}: java.lang.NullPointerException" in out, out


# ── safepoint_hijack companion (libsp_hijack_mode{0,1,2}) ────────────────────

def _run_sp(mode, tmp_path):
    lib = agent("npe-stub", lib=f"sp_hijack_mode{mode}")
    return run(["java", f"-agentpath:{lib}", "-cp", _CP, "TestNPE", "0"],
               timeout=60, cwd=tmp_path)


def _assert_app_survived(out, code, what):
    assert code == 0, f"{what} exited {code}:\n{out}"
    assert "TestNPE finished normally" in out, f"{what}: app did not complete:\n{out}"
    assert "A fatal error has been detected" not in out, out
    assert "ERR  find_symbol" not in out, f"{what}: a safepoint symbol did not resolve:\n{out}"


def test_safepoint_hijack_mode0_observes_state(tmp_path):
    """sp0 is read-only: every SafepointMechanism / SafepointSynchronize symbol
    resolves and _state reads as _not_synchronized at VMInit."""
    out, code = _run_sp(0, tmp_path)
    _assert_app_survived(out, code, "sp0")
    assert "MODE 0 — observation only" in out, out
    assert "= 0 (_not_synchronized)" in out, f"_state not readable:\n{out}"
    assert "VMThread::execute  @ 0x0" not in out, out


def test_safepoint_hijack_mode1_runs_doit_at_safepoint(tmp_path):
    """sp1 hands VMThread::execute a VM_ForceSafepoint copy whose doit() slot
    (found by vtable scan, not a hard-coded index) logs from the VMThread. It
    must run exactly once, while _state == _synchronized, and the VM must be
    back to _not_synchronized afterwards."""
    out, code = _run_sp(1, tmp_path)
    _assert_app_survived(out, code, "sp1")
    assert re.search(r"VM_Operation built — doit\(\) at slot \d+", out), out
    assert out.count("doit() running on VMThread!") == 1, \
        f"doit() must run exactly once (a wrong slot runs it as another method):\n{out}"
    assert "SafepointSynchronize::_state = 2 (_synchronized)" in out, \
        f"doit() did not run inside a safepoint:\n{out}"
    assert "_state after safepoint = 0 (_not_synchronized)" in out, out


def test_safepoint_hijack_mode2_swaps_then_restores(tmp_path):
    """sp2 swaps the armed/disarmed poll-page values for ~3s, then restores
    them. The restore must happen exactly once (VMDeath/Agent_OnUnload are
    idempotent no-ops afterwards) and the app must run normally."""
    out, code = _run_sp(2, tmp_path)
    _assert_app_survived(out, code, "sp2")
    m = re.search(r"armed\s+was (0x[0-9a-f]+) → now (0x[0-9a-f]+)", out)
    assert m and m.group(1) != m.group(2), f"poll values were not swapped:\n{out}"
    assert out.count("MODE 2 — poll values restored") == 1, \
        f"poll values must be restored exactly once:\n{out}"


@_needs_compact_headers
def test_npe_stub_mode1_klass_surgery_translates_npe(tmp_path):
    """Mode 1 (markWord narrow-klass surgery): the NPE must surface as
    IllegalStateException, the app must catch it, and the JVM must exit
    cleanly — no fatal error, no hs_err.

    Regression: KLASS_MASK 0xFFFFF00000000000 assumed the narrowKlass field at
    bits [63:44], silently dropping klass-id bits [43:42]. On SapMachine 25
    builds where the NPE/ISE narrowKlass ids differ in those bits, the mutated
    oop had a garbage klass and the JVM died with SIGSEGV in
    LinkResolver::runtime_resolve_virtual_method. The correct JEP 450 field is
    bits [63:42] (22 bits, klass_shift = 42). cwd is tmp_path so a hypothetical
    future crash writes its hs_err outside the repo."""
    out, code = run([
        "java", COH, f"-agentpath:{MODE1}", "-cp", _CP, "TestNPE", "1",
    ], timeout=60, cwd=tmp_path)
    assert code == 0, f"mode 1 run crashed (exit {code}):\n{out}"
    assert "mutating klass to ISE" in out, \
        f"klass surgery did not run (fail-closed guard refused?):\n{out}"
    assert "Caught IllegalStateException" in out, \
        f"NPE was not translated to IllegalStateException:\n{out}"
    assert "TestNPE finished normally" in out, f"App did not complete:\n{out}"
    assert "A fatal error has been detected" not in out, out


def _run_mode1_edge(case, tmp_path, extra_vm_args=()):
    """Run TestNPEEdge <case> under the mode-1 klass-surgery agent. cwd is
    tmp_path so a hypothetical crash writes hs_err outside the repo."""
    return run([
        "java", COH, *extra_vm_args, f"-agentpath:{MODE1}",
        "-cp", _CP, "TestNPEEdge", case,
    ], timeout=120, cwd=tmp_path)


@_needs_compact_headers
def test_npe_stub_mode1_subclass_refused_by_guard(tmp_path):
    """An NPE subclass must NOT be mutated: its markWord klass bits differ
    from exact-NPE, so the fail-closed guard refuses and the subclass
    propagates with its real type. JVM must stay healthy."""
    out, code = _run_mode1_edge("subclass", tmp_path)
    assert code == 0, f"subclass edge run crashed (exit {code}):\n{out}"
    assert "refusing to mutate" in out, \
        f"fail-closed guard did not log a refusal for an NPE subclass:\n{out}"
    assert "OK: subclass kept its type" in out, \
        f"subclass NPE was translated (guard failed?):\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
def test_npe_stub_mode1_jit_stress_all_translated(tmp_path):
    """README claim: translation works regardless of compilation tier. 50k
    implicit NPEs force C2 compilation of the throw site; every one must
    still surface as IllegalStateException."""
    out, code = _run_mode1_edge("stress", tmp_path)
    assert code == 0, f"stress edge run failed (exit {code}):\n{out}"
    assert "stress: ise=50000 npe=0 other=0" in out, \
        f"not all 50k NPEs were translated:\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
def test_npe_stub_mode1_identity_hash_preserved(tmp_path):
    """The surgery may only replace the narrowKlass bits [63:42]. An identity
    hash installed before the throw (bits [38:8]) must survive."""
    out, code = _run_mode1_edge("hash", tmp_path)
    assert code == 0, f"hash edge run failed (exit {code}):\n{out}"
    assert "HASH_PRESERVED" in out, \
        f"identity hash bits were clobbered by the klass surgery:\n{out}"
    assert "same_obj=true" in out, f"catch block saw a different object:\n{out}"


@_needs_compact_headers
def test_npe_stub_mode1_uncaught_npe_exits_cleanly(tmp_path):
    """An NPE that escapes main must surface as IllegalStateException with a
    normal 'Exception in thread main' report and exit code 1 — never a fatal
    JVM error."""
    out, code = _run_mode1_edge("escape", tmp_path)
    assert code == 1, f"uncaught NPE should exit 1, got {code}:\n{out}"
    assert 'Exception in thread "main" java.lang.IllegalStateException' in out, \
        f"uncaught NPE did not surface as IllegalStateException:\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
def test_npe_stub_mode1_multithreaded(tmp_path):
    """8 threads x 2000 NPEs concurrently: every throw must translate, and
    the JVM must not be destabilised by concurrent header writes on distinct
    objects."""
    out, code = _run_mode1_edge("threads", tmp_path)
    assert code == 0, f"threads edge run failed (exit {code}):\n{out}"
    assert "all 16000 NPEs surfaced as ISE" in out, \
        f"some concurrent throws were not translated:\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
def test_npe_stub_mode1_sameframe_dispatch_quirk(tmp_path):
    """Characterized JVMTI posting-order limit (see README Notes): when the
    try/catch is in the SAME frame that throws, the handler is selected by the
    original NPE type before the Exception event posts, so the NPE catch block
    receives an ISE-typed object. NPE/ISE are field-less siblings, so this is
    coherent (no crash) — assert the quirk stays exactly as documented."""
    out, code = _run_mode1_edge("sameframe", tmp_path)
    assert code == 0, f"sameframe edge run crashed (exit {code}):\n{out}"
    assert "sameframe: NPE_HANDLER caught=java.lang.IllegalStateException" in out, \
        f"same-frame dispatch quirk changed — update README Notes:\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
def test_npe_stub_mode1_monitor_unwind_persists(tmp_path):
    """Throwing out of a synchronized block on the exception object: on
    SapMachine 25 the surgery must survive the monitor exit on unwind. If a
    JVM with header-displacing locking ever restores the original mark, this
    test catches the behavioural change."""
    out, code = _run_mode1_edge("monitorunwind", tmp_path)
    assert code == 0, f"monitorunwind edge run crashed (exit {code}):\n{out}"
    assert "monitorunwind: ISE caught=" in out, \
        f"monitor exit on unwind reverted the klass surgery (or translation failed):\n{out}"
    assert "same_obj=true" in out, f"catch block saw a different object:\n{out}"


@_needs_compact_headers
def test_npe_stub_mode1_rethrow_stays_ise(tmp_path):
    """The translated object must be stable: catching the ISE and rethrowing
    it must not flip it back to NPE or produce a third type."""
    out, code = _run_mode1_edge("rethrow", tmp_path)
    assert code == 0, f"rethrow edge run crashed (exit {code}):\n{out}"
    assert "OK: rethrow stayed java.lang.IllegalStateException" in out, \
        f"rethrown ISE changed type:\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
def test_npe_stub_mode1_explicit_throw_sameframe_quirk(tmp_path):
    """The same-frame posting-order limit also applies to an explicit `throw`:
    the NPE catch block receives the (already-mutated) ISE-typed object.
    Assert the documented quirk stays exactly this — including object
    identity (same_obj=true)."""
    out, code = _run_mode1_edge("throwx", tmp_path)
    assert code == 0, f"throwx edge run crashed (exit {code}):\n{out}"
    assert ("throwx: NPE_HANDLER caught=java.lang.IllegalStateException "
            "same_obj=true") in out, \
        f"explicit-throw same-frame quirk changed — update README Notes:\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
def test_npe_stub_mode1_legacy_headers_disengage(tmp_path):
    """-XX:-UseCompactObjectHeaders leaves no klass bits in the markWord. The
    agent must detect this (ISE klass bits read as 0) and disengage with an
    actionable message: no translation, no header writes, JVM healthy."""
    out, code = _run_mode1_edge("subclass", tmp_path,
                                extra_vm_args=("-XX:-UseCompactObjectHeaders",))
    assert code == 0, f"legacy-headers run crashed (exit {code}):\n{out}"
    assert "ise_klass_bits=0x0000000000000000" in out, \
        f"expected disengaged klass-bits cache under legacy headers:\n{out}"
    assert "Run with -XX:+UseCompactObjectHeaders" in out, out
    assert "mutating klass to ISE" not in out, \
        f"agent wrote klass bits under legacy headers — corruption risk:\n{out}"
    assert "A fatal error has been detected" not in out, out


# ── npe-stub mode 1: collector matrix ────────────────────────────────────────
# The surgery writes to live object headers while a collector may be scanning
# or moving the same heap. Translation must hold under every collector this
# JVM supports; unsupported ones are probed and skipped.

_NPE_GC_MATRIX = [
    ("serial", ["-XX:+UseSerialGC"]),
    ("parallel", ["-XX:+UseParallelGC"]),
    ("g1", ["-XX:+UseG1GC"]),
    ("zgc", ["-XX:+UseZGC"]),
]


@_needs_compact_headers
@pytest.mark.parametrize("gc_name,gc_flags", _NPE_GC_MATRIX,
                         ids=[name for name, _ in _NPE_GC_MATRIX])
@pytest.mark.parametrize("case", ["stress", "hash"])
def test_npe_stub_mode1_gc_matrix(gc_name, gc_flags, case, tmp_path):
    """stress: 50k hot-site throws under a moving/concurrent collector must all
    translate. hash: identity hash must survive surgery while the collector
    runs (compact headers share the markWord with the narrowKlass bits)."""
    if not _gc_supported(gc_flags):
        pytest.skip(f"{gc_name} not available in this JVM")
    out, code = _run_mode1_edge(case, tmp_path, extra_vm_args=tuple(gc_flags))
    assert code == 0, f"{case} under {gc_name} crashed (exit {code}):\n{out}"
    expected = ("stress: ise=50000 npe=0 other=0" if case == "stress"
                else "HASH_PRESERVED")
    assert expected in out, \
        f"mode-1 {case} broke under {gc_name}:\n{out}"
    assert "A fatal error has been detected" not in out, out


@_needs_compact_headers
@pytest.mark.parametrize("tier_flags", [["-Xint"], ["-XX:TieredStopAtLevel=1"]],
                         ids=["interpreted", "c1-only"])
def test_npe_stub_mode1_jit_tiers(tier_flags, tmp_path):
    """Translation must hold at every compilation tier: fully interpreted and
    C1-only runs of the 50k-throw stress case. (Default-tier C2 coverage is
    test_npe_stub_mode1_jit_stress_all_translated.)"""
    out, code = _run_mode1_edge("stress", tmp_path, extra_vm_args=tuple(tier_flags))
    assert code == 0, f"stress under {tier_flags} crashed (exit {code}):\n{out}"
    assert "stress: ise=50000 npe=0 other=0" in out, \
        f"not all 50k NPEs translated under {tier_flags}:\n{out}"
    assert "A fatal error has been detected" not in out, out


def test_npe_stub_mode1_double_agent_load(tmp_path):
    """Loading the mode-1 agent TWICE: the second Exception callback sees an
    object whose klass bits are already ISE, so the fail-closed guard must
    refuse it — and both agents must revert cleanly."""
    probe, _code = run([
        "java", COH, f"-agentpath:{MODE1}",
        "-cp", _CP, "TestNPE", "1"], timeout=60, cwd=tmp_path)
    if "Caught IllegalStateException" not in probe:
        pytest.skip("JVM lacks compact object headers")
    out, code = run([
        "java", COH,
        f"-agentpath:{MODE1}",
        f"-agentpath:{MODE1}",
        "-cp", _CP, "TestNPE", "1",
    ], timeout=60, cwd=tmp_path)
    assert code == 0, f"double-loaded mode-1 agent crashed (exit {code}):\n{out}"
    assert "Caught IllegalStateException" in out, \
        f"translation broke with two agents installed:\n{out}"
    assert "A fatal error has been detected" not in out, out
