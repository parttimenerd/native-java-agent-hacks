# method-call-counter

JVMTI agent that counts interpreted method invocations by installing an inline
trampoline at each method's `_from_interpreted_entry` point.

## Technique

Overwrites the first instruction of the interpreted entry stub with a branch to
a trampoline (ARM64 hand-written assembly). The trampoline saves `x0–x8` and
the link register, atomically increments a global counter, restores registers,
then jumps to the displaced original instruction and continues normally.

## Status

Early prototype — the trampoline infrastructure is in place but the agent does
not yet target specific methods at startup. Total call count is printed on
VMDeath and agent unload/removal.

## Notes

- ARM64-specific assembly; not portable to x86-64 without a separate
  trampoline implementation.
- Verified on: SapMachine 25 aarch64 macOS Sequoia.
