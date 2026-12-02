"""npe-stub (mode 0 + mode 1 klass surgery). Mode 2 is a deliberate crash
demo and is never exercised by the test suite."""
import os

import pytest

from conftest import REPO, _gc_supported, jdk_major_version, lib_ext, run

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
    assert os.path.exists(f"{REPO}/npe-stub/libnpe_hijack_mode0.{lib_ext()}"), \
        "libnpe_hijack_mode0.dylib not found — run make -C npe-stub all"


def test_npe_mode1_builds():
    """npe-stub mode 1 builds; runtime behavior is JVM-version-specific."""
    assert os.path.exists(f"{REPO}/npe-stub/libnpe_hijack_mode1.{lib_ext()}"), \
        "libnpe_hijack_mode1.dylib not found — run make -C npe-stub all"


def test_npe_stub_mode0_loads_gracefully():
    """Mode 0 either rewrites the NPE stub (JVM-version dependent) or disables
    itself gracefully; either way the JVM must survive and the app must run."""
    out, code = run([
        "java", f"-agentpath:{REPO}/npe-stub/libnpe_hijack_mode0.{lib_ext()}",
        "-cp", f"{REPO}/npe-stub", "TestNPE", "0",
    ], timeout=60)
    assert code == 0, f"mode 0 run exited {code}:\n{out}"
    patched = "MODE 0:" in out or "stub patched" in out
    disabled = "not found" in out or "disabling" in out
    assert patched or disabled, f"Agent neither patched nor cleanly disabled:\n{out}"
    assert "Caught" in out, f"App did not run to its catch block:\n{out}"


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
        "java", f"-agentpath:{REPO}/npe-stub/libnpe_hijack_mode1.{lib_ext()}",
        "-cp", f"{REPO}/npe-stub", "TestNPE", "1",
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
        "java", *extra_vm_args,
        f"-agentpath:{REPO}/npe-stub/libnpe_hijack_mode1.{lib_ext()}",
        "-cp", f"{REPO}/npe-stub", "TestNPEEdge", case,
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
    agent must detect this (ISE klass bits read as 0) and silently disengage:
    no translation, no header writes, JVM healthy."""
    out, code = _run_mode1_edge("subclass", tmp_path,
                                extra_vm_args=("-XX:-UseCompactObjectHeaders",))
    assert code == 0, f"legacy-headers run crashed (exit {code}):\n{out}"
    assert "ise_klass_bits=0x0000000000000000" in out, \
        f"expected disengaged klass-bits cache under legacy headers:\n{out}"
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
        "java", f"-agentpath:{REPO}/npe-stub/libnpe_hijack_mode1.{lib_ext()}",
        "-cp", f"{REPO}/npe-stub", "TestNPE", "1"], timeout=60, cwd=tmp_path)
    if "Caught IllegalStateException" not in probe:
        pytest.skip("JVM lacks compact object headers")
    out, code = run([
        "java",
        f"-agentpath:{REPO}/npe-stub/libnpe_hijack_mode1.{lib_ext()}",
        f"-agentpath:{REPO}/npe-stub/libnpe_hijack_mode1.{lib_ext()}",
        "-cp", f"{REPO}/npe-stub", "TestNPE", "1",
    ], timeout=60, cwd=tmp_path)
    assert code == 0, f"double-loaded mode-1 agent crashed (exit {code}):\n{out}"
    assert "Caught IllegalStateException" in out, \
        f"translation broke with two agents installed:\n{out}"
    assert "A fatal error has been detected" not in out, out
