"""experiments/vmstructs-probe — read-only gHotSpotVMStructs filter dump."""
import re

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


# ── output correctness ───────────────────────────────────────────────────────

_LINE = re.compile(r"^VMSTRUCT (\S+)::(\S+) offset=(\d+)$", re.M)


def _probe(opts):
    out, code = run(["java", f"-agentpath:{agent('experiments/vmstructs-probe')}={opts}",
                     "-version"], timeout=60)
    assert code == 0, f"rc={code} for {opts!r}:\n{out}"
    assert "A fatal error has been detected" not in out, out
    return out


def test_probe_finds_method_entry_offsets():
    """The fields the Method*-surgery agents depend on must be present with a
    plausible (non-zero, pointer-aligned) offset."""
    entries = {(t, f): int(o) for t, f, o in _LINE.findall(_probe("_i2i_entry,_from_interpreted"))}
    for key in (("Method", "_i2i_entry"), ("Method", "_from_interpreted_entry")):
        assert key in entries, f"{key} missing: {entries}"
        assert entries[key] > 0 and entries[key] % 8 == 0, f"implausible offset {key}={entries[key]}"


def test_probe_match_is_case_insensitive():
    lower = set(_LINE.findall(_probe("_i2i_entry")))
    upper = set(_LINE.findall(_probe("_I2I_ENTRY")))
    assert lower and lower == upper, f"case-insensitive match differs: {lower} vs {upper}"


def test_probe_every_line_matches_filter_and_count_agrees():
    tokens = ["Method", "_entry"]
    out = _probe(",".join(tokens))
    lines = _LINE.findall(out)
    assert lines, out
    for t, f, _o in lines:
        assert any(tok.lower() in t.lower() or tok.lower() in f.lower() for tok in tokens), \
            f"{t}::{f} does not match any of {tokens}"
    m = re.search(r"vmstructs-probe: matches=(\d+)", out)
    assert m and int(m.group(1)) == len(lines), f"matches= disagrees with {len(lines)} lines"


def test_probe_static_field_offset_is_zero():
    """Static entries (e.g. Universe::_collectedHeap) carry their address in a
    separate column; the probe's offset column is 0 for them (README)."""
    entries = {(t, f): int(o) for t, f, o in _LINE.findall(_probe("_collectedHeap"))}
    assert entries.get(("Universe", "_collectedHeap")) == 0, entries


def test_probe_log_keyword_uses_default_filter_and_quiet_silences_info():
    """quiet is a log directive, not a filter: the default filter applies, the
    [hotpatch] lines disappear, the VMSTRUCT lines stay."""
    out = _probe("quiet")
    assert "[hotpatch]" not in out, out
    assert _LINE.search(out), f"default filter produced no VMSTRUCT lines:\n{out}"
    assert re.search(r"^VMSTRUCT \S*DCmd\S*::|^VMSTRUCT \S+::\S*name", out, re.M | re.I), out


def test_probe_reports_ignored_tokens_past_cap():
    out = _probe(",".join(f"F{i}" for i in range(20)))
    assert "more than 16 filter tokens — ignoring 'F16' and later" in out, out
