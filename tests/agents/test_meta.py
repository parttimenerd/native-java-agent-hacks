"""Source-hygiene gates over the agent C/C++ sources (AGENTS.md rules 4 & 6)."""
import re

from conftest import REPO, agent_sources


def test_every_agent_has_an_unload_fallback():
    missing = [
        str(source.relative_to(REPO))
        for source in agent_sources()
        if "Agent_OnUnload(" not in source.read_text(errors="replace")
    ]
    assert not missing, (
        "Every source exporting Agent_OnLoad must export Agent_OnUnload; missing:\n"
        + "\n".join(missing)
    )


def test_no_bare_vtable_slot_numbers():
    """Vtable slot indices must come from hp::find_vtable_slot, never literals."""
    bad = []
    pat = re.compile(r"\b[A-Za-z_]*SLOT_[A-Z0-9_]*\s*=\s*\d+")
    for source in agent_sources():
        for i, line in enumerate(source.read_text(errors="replace").splitlines(), 1):
            if pat.search(line) and not line.strip().startswith(("*", "/", "//")):
                bad.append(f"{source.relative_to(REPO)}:{i}: {line.strip()}")
    assert not bad, (
        "Hardcoded vtable slot numbers — use hp::VtableSlot + "
        "hp::find_vtable_slot instead:\n" + "\n".join(bad)
    )


# Bare HP_SLOT/HP_FN (no _ARGS) is only permitted where the target symbol is a
# verified single zero-arg overload — anything with parameters or overloads must
# use the _ARGS variants so the demangler anchor disambiguates at load time.
# Entries below were each verified against the demangled libjvm symbol table.
VERIFIED_ZERO_ARG_SINGLE_OVERLOAD = {
    "DumpWriter::flush",
    "G1EdenPool::get_memory_usage",
    "JfrChunkWriter::close",
    "JfrRepository::chunkwriter",
    "JfrRepository::instance",
    "JfrSafepointClearVMOperation::doit",
    "JfrSafepointWriteVMOperation::doit",
    "VM_G1CollectForAllocation::doit",
    "VM_G1CollectFull::doit",
    "VM_G1PauseCleanup::doit",
    "VM_HandshakeAllThreads::doit",
    "VM_G1PauseConcurrent::doit",
    "VM_G1PauseConcurrent::doit_epilogue",
    "VM_G1PauseRemark::doit",
    "VM_G1TryInitiateConcMark::doit",
    "VM_GC_Operation::doit_epilogue",
    "VM_GC_Sync_Operation::doit_epilogue",
    "VM_HeapDumper::doit",
    "VM_Operation::doit_epilogue",
    "VM_Operation::doit_prologue",
    "MetaspaceGC::compute_new_size",
    "VM_ShenandoahOperation::doit_epilogue",
    "VM_ShenandoahReferenceOperation::doit_epilogue",
    "VM_ThreadDump::doit",
    "VM_ZOperation::doit_epilogue",
}


def test_unanchored_hp_macros_are_verified_zero_arg_single_overloads():
    """Bare HP_SLOT/HP_FN (without _ARGS) must target a verified zero-arg,
    single-overload symbol — everything else needs an argument anchor."""
    pat = re.compile(r"HP_(?:SLOT|FN|SLOT_INHERITED)\(([^)]*)\)")
    bad = []
    for source in agent_sources():
        for i, line in enumerate(source.read_text(errors="replace").splitlines(), 1):
            if "_ARGS" in line:
                continue
            m = pat.search(line)
            if not m:
                continue
            args = [a.strip() for a in m.group(1).split(",")]
            if len(args) < 2:
                continue
            # last two args are (class, method) for every variant
            target = f"{args[-2]}::{args[-1]}"
            if target not in VERIFIED_ZERO_ARG_SINGLE_OVERLOAD:
                bad.append(f"{source.relative_to(REPO)}:{i}: {target}")
    assert not bad, (
        "Unanchored HP_SLOT/HP_FN on symbols not verified as zero-arg, "
        "single-overload — use the _ARGS variants with an argument anchor "
        "(or verify and extend VERIFIED_ZERO_ARG_SINGLE_OVERLOAD):\n" + "\n".join(bad)
    )
