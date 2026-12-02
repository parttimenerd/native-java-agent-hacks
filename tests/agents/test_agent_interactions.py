"""Cross-agent interaction contracts.

Some agents patch the *same* JVM vtable slot. When two such agents are loaded
together, only one can own the slot: slot auto-recovery (`hp::find_vtable_slot`)
locates a slot by finding the target method's function pointer in the vtable,
and once the first agent has swapped that pointer for its own replacement, the
second agent can no longer locate the slot. This is a documented, deliberate
limitation (see heap-dumper-sanitizer README: a second loader "cannot find its
vtable slots (the first already patched them)").

The robust contract for a contested slot is therefore: the second agent refuses
cleanly (Agent_OnLoad returns JNI_ERR → exit 1, no crash, no hang), while the
first agent survives untouched. This module pins that contract for the agents
known to share `HeapDumpDCmd::execute`.
"""

from conftest import agent, run


def _load(agent_specs):
    args = ["java"]
    for name, opts in agent_specs:
        spec = f"-agentpath:{agent(name)}"
        if opts:
            spec += f"={opts}"
        args.append(spec)
    args.append("-version")
    return run(args, timeout=90)


def test_shared_heap_dump_slot_second_loader_refuses_cleanly():
    """heap-dumper-sanitizer and dcmd-policy both patch HeapDumpDCmd::execute.
    Loaded sanitizer-first, the sanitizer takes the slot; dcmd-policy's slot
    recovery then fails, so it must refuse cleanly (rc 1) and report the failed
    patch — never crash. The first agent (sanitizer) survives."""
    out, code = _load([
        ("experiments/heap-dumper-sanitizer", ""),
        ("experiments/dcmd-policy", "heap_dump=refuse"),
    ])
    assert code == 1, f"second loader must refuse with exit 1, got {code}:\n{out}"
    assert "sanitizer active" in out, f"first agent (sanitizer) did not survive:\n{out}"
    assert "dcmd-policy" in out and "failed" in out.lower(), \
        f"dcmd-policy did not report its failed patch:\n{out}"
    assert "A fatal error has been detected" not in out, f"crash:\n{out}"
    assert "hs_err" not in out, f"crash log written:\n{out}"


def test_shared_heap_dump_slot_order_independent_refusal():
    """The same contention holds regardless of load order: loaded dcmd-policy
    first, it owns the slot and heap-dumper-sanitizer must refuse cleanly."""
    out, code = _load([
        ("experiments/dcmd-policy", "heap_dump=refuse"),
        ("experiments/heap-dumper-sanitizer", ""),
    ])
    assert code == 1, f"second loader must refuse with exit 1, got {code}:\n{out}"
    assert "heap-dumper-sanitizer" in out and "patch failed" in out.lower(), \
        f"sanitizer did not report its failed patch:\n{out}"
    assert "A fatal error has been detected" not in out, f"crash:\n{out}"
    assert "hs_err" not in out, f"crash log written:\n{out}"


def test_disjoint_agents_coexist():
    """Agents patching *different* subsystems must coexist: dcmd-policy
    (HeapDumpDCmd::execute) + method-call-counter (Method* entry points) patch
    disjoint mechanisms, so both load and the JVM runs to completion."""
    out, code = _load([
        ("experiments/dcmd-policy", "heap_dump=refuse"),
        ("experiments/method-call-counter", "method=java/lang/String.length"),
    ])
    assert code == 0, f"disjoint agents must coexist, got {code}:\n{out}"
    assert "dcmd-policy" in out, f"dcmd-policy did not load:\n{out}"
    assert "experiments/method-call-counter" in out, f"method-call-counter did not load:\n{out}"
