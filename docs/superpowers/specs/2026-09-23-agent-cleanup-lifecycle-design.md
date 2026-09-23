# Agent cleanup lifecycle design

**Date:** 2026-09-23

## Goal

Give every native agent a reliable unload path without registering a `VMDeath`
callback when `Agent_OnUnload` is sufficient. Agents that alter live JVM state
must still restore it before the VM enters its dead phase.

## Lifecycle semantics

`Agent_OnUnload` is called when an agent library is about to be unloaded. This
includes effective unload caused by normal VM termination and VM failure, except
for uncontrolled process shutdown. When normal termination also produces a
`VMDeath` event, the event is delivered first. The VM remains in the JVMTI live
phase until the `VMDeath` callback returns and enters the dead phase afterward.

Consequently, `Agent_OnUnload` is the default cleanup hook, but it is too late
for cleanup that must use a live JVM or protect the VM's native teardown from an
installed hook. `VMDeath` is an early-cleanup hook for those cases, not a
mandatory callback for every agent.

## Policy

Every source that exports `Agent_OnLoad` must export `Agent_OnUnload`.

An agent must additionally register and enable `JVMTI_EVENT_VM_DEATH` when it
owns state that must be released before the VM enters the dead phase. This
includes:

- shared or per-instance vtable patches;
- inline code patches or `Method*` entry-point swaps;
- JNI global references;
- native threads or resources that can call into, or are called by, the live VM;
- cleanup requiring JNI or a JVMTI function unavailable in the dead phase.

`Agent_OnUnload` alone is sufficient for stateless probes, benchmarks,
counter-only observers, and ordinary native resources that do not interact with
the VM during teardown.

## Cleanup structure

Agents requiring both hooks use one idempotent native cleanup path. `VMDeath`
invokes it first; `Agent_OnUnload` invokes it as a fallback for startup failure,
agent removal, or other unload paths. A second invocation performs no work and
does not print duplicate summaries.

The unload function must not call the `VMDeath` callback with fabricated null
arguments. The callback can require a valid `JNIEnv*`, and logging `VMDeath`
from an unrelated unload path is misleading. Instead, both entry points call an
appropriately named cleanup function.

JNI-dependent cleanup remains in the live-phase callback. The shared native
cleanup remains safe when `Agent_OnUnload` runs in the dead phase. If an agent
has both kinds of work, its cleanup is split so the VM-dependent part accepts
the valid callback environment while native restoration remains available to
the unload fallback.

## Repository-wide migration

All C and C++ sources exporting `Agent_OnLoad` are in scope, including top-level
agents, experiments, probes, benchmarks, and test agents. Existing uncommitted
work must be preserved.

For each source:

1. Classify its persistent state using the policy above.
2. Add or normalize `Agent_OnUnload`.
3. Retain or add `VMDeath` only when early cleanup is required.
4. Remove unnecessary `VMDeath` callbacks used only for counters or summaries.
5. Make dual-hook cleanup idempotent and safe after partial initialization.
6. Keep VM-dependent and purely native cleanup separate where required.

## Validation

A repository policy test discovers every source that exports `Agent_OnLoad` and
asserts that it also exports `Agent_OnUnload`. The test also maintains an
explicit, documented set of agents requiring early cleanup and checks that each
registers and enables `JVMTI_EVENT_VM_DEATH`. This makes exceptions reviewable
instead of relying on broad text matching.

The policy test is written and observed failing before production sources are
changed. Agents are then migrated in small groups. Each group is compiled before
running the complete behavioral test suite and root `make check`. Existing
runtime assertions continue to verify agent behavior; lifecycle assertions add
coverage without replacing those tests.

## Documentation

`AGENTS.md` will state the necessity-based rule and explain the event ordering.
`hotpatch/HACKING.md` will show both the unload-only pattern and the dual-hook
pattern used by patching agents.

## Non-goals

- Introducing a lifecycle macro that hides callback registration.
- Calling JNI from `Agent_OnUnload` without proving a valid live-phase context.
- Treating uncontrolled process termination as recoverable.
- Refactoring unrelated agent behavior.