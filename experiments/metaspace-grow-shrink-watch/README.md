# metaspace-grow-shrink-watch

Watches the Metaspace "high-water mark" decisions the JVM makes after each GC:
whether to let Metaspace **grow**, **shrink** the threshold so a collection is
triggered sooner, or hold **steady** — and tracks the trajectory of the
threshold itself.

## What it observes

After a GC that may unload classes, the JVM recomputes the Metaspace threshold
in `MetaspaceGC::compute_new_size()`. That static function reads the committed
size and the `_shrink_factor` damping percentage (which it maintains itself:
reset to 0 by any call that does not shrink, otherwise stepped 0 → 10 → 40 →
100 on successive shrink attempts), then rewrites the static `MetaspaceGC::_capacity_until_GC`:

- **raise** it → Metaspace may GROW before the next GC-induced collection
- **lower** it → SHRINK the threshold, triggering a GC sooner

Each call is one decision; its outcome is exactly the sign of the delta in
`_capacity_until_GC` across the call. The agent snapshots
`_capacity_until_GC` / `_shrink_factor` before and after delegating to the real
`compute_new_size()` and classifies grow / shrink / steady.

## Output

Verbose (`=verbose`) logs each decision as it happens:

```
[metaspace-gsw] grow: capacity_until_GC 8388608 -> 25165824 bytes (shrink_factor=0)
[metaspace-gsw] shrink: capacity_until_GC 512950272 -> 268435456 bytes (shrink_factor=100)
```

A summary is printed at VM shutdown:

```
[metaspace-gsw] 26 threshold decisions: 15 grow, 3 shrink, 8 steady
[metaspace-gsw] capacity_until_GC ranged 8388608 .. 512950272 bytes
```

## Technique

`MetaspaceGC` is a static utility class with **no vtable**, so a vtable patch is
impossible. Instead this agent uses `hp::InlinePatch` on the
`compute_new_size()` entry (`HP_FN` resolves the single zero-arg overload by its
demangled name). The two statics are located by their Itanium-mangled `__DATA`
symbols via `hp::find_symbol`, named through `HP_MANGLE` (never raw literals).

### macOS aarch64 __TEXT write

Patching a libjvm `__TEXT` function on Apple Silicon cannot use
`vm_protect(RW|RWX)`: the page's *maximum* protection is R-X, so adding write
fails with `KERN_INVALID_ARGUMENT`. `InlinePatch` therefore uses a
copy-on-write **remap** (`patch_text_bytes_macos`): copy the page into a fresh
RW region, apply the trampoline edit, flip the copy to R-X, and `vm_remap` it
over the original page with `VM_FLAGS_OVERWRITE`. The remapped page carries
max-protection RWX, so `revert()` reliably restores the original bytes on
VMDeath/unload (rule 6). This fix lives in `hotpatch/hotpatch.h` and benefits
every inline-patching agent.

The hook runs on the VMThread inside a GC epilogue with JVM locks held, so it is
strictly async-signal-safe (rule 8): plain loads of the two statics, atomic
counters, and (verbose only) `snprintf` into a stack buffer + `write(2)` — no
stdio locks, no malloc, no JVM calls.

## Build / Test

```sh
make all
make test
```

The demo (`MetaspaceGswDemo`) grows committed Metaspace by retaining many hidden
classes past a low `-XX:MetaspaceSize`, then releases them and forces GCs, so
grow decisions always appear (shrink decisions only once the damping has
ramped up, so they are not guaranteed). `make check` asserts at least one grow
decision, the threshold trajectory line, and a clean revert.

Options: `quiet` (errors only) | `verbose` (one line per decision).

## Platform

SapMachine / OpenJDK 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
