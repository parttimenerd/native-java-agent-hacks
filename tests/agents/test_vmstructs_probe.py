"""experiments/vmstructs-probe."""
from conftest import agent, run

def test_vmstructs_probe_resolves_fields():
    """Probe must resolve gHotSpotVMStructs offsets for HeapDump/DCmd fields."""
    out, code = run([
        "java",
        f"-agentpath:{agent('experiments/vmstructs-probe')}=HeapDump,DCmd,file,path,output,name",
        "-version",
    ])
    assert code == 0, f"probe run exited {code}:\n{out}"
    assert "vmstructs-probe: matches=" in out, f"Missing match summary:\n{out}"


# ── option robustness: the field filter is a comma-tokenized operator string ──
# No match, an empty filter (falls back to the default), only commas, and more
# than the 16-token cap must all resolve without crashing.


def test_probe_unknown_fields_match_nothing_without_crash():
    out, code = run([
        "java",
        f"-agentpath:{agent('experiments/vmstructs-probe')}=NoSuchStruct,ZZZ",
        "-version",
    ], timeout=60)
    assert code == 0, f"rc={code}:\n{out}"
    assert "vmstructs-probe: matches=0" in out, f"expected 0 matches:\n{out}"


def test_probe_empty_filter_uses_default():
    """An empty option string must fall back to the default field filter."""
    out, code = run([
        "java", f"-agentpath:{agent('experiments/vmstructs-probe')}=", "-version",
    ], timeout=60)
    assert code == 0, f"rc={code}:\n{out}"
    assert "filter=HeapDump,DCmd" in out, f"default filter not used:\n{out}"
    assert "matches=" in out, f"no match summary:\n{out}"


def test_probe_more_tokens_than_cap_survives():
    """The tokenizer is capped at 16 tokens; supplying 20 must truncate safely."""
    opts = ",".join(f"F{i}" for i in range(20))
    out, code = run([
        "java", f"-agentpath:{agent('experiments/vmstructs-probe')}={opts}",
        "-version",
    ], timeout=60)
    assert code == 0, f"rc={code}:\n{out}"
    assert "A fatal error has been detected" not in out, out
