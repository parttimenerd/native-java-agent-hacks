# template-interpreter-patch

JVMTI agent demo of patching HotSpot's template-interpreter dispatch tables —
the `TemplateInterpreter::_normal_table` / `_active_table` technique listed in
`AGENTS.md`.

## What it demonstrates

The template interpreter executes a bytecode by jumping through a dispatch
table: `address table[TosState][256]`, one generated machine-code *codelet* per
(top-of-stack state, bytecode) pair. Both tables live in writable `.bss`, so no
page-protection changes are needed.

On `VMInit` the agent:

1. Resolves both tables with `hp::find_local_symbol` (they are not exported).
2. For each of the 10 TOS states, generates a small wrapper codelet that saves
   the caller-saved integer registers, calls `ti_hook()` (one atomic
   increment), restores the registers and jumps to the original `iconst_0`
   handler.
3. Points the `iconst_0` entry of both tables at the wrappers.

```
_active_table[vtos][iconst_0] ──► wrapper ──► ti_hook()  (count++)
                                     └──────► original iconst_0 codelet
```

On `VMDeath` it prints how often the hook fired, then writes the original
handler addresses back (`Agent_OnUnload` does the same). The wrapper page is
deliberately leaked, as another thread may still be executing a wrapper.

`Demo.java` runs a loop and prints `sum(0..999) = 499500`, which shows the
wrappers preserve the semantics of `iconst_0`.

## Requires `-Xint`

Only interpreted code dispatches through these tables; JIT-compiled methods
never execute the hooked codelet. `make test` / `make check` therefore run with
`-Xint`. Without `-Xint` the hook still fires during start-up (everything runs
interpreted at first), just less often.

## Build & run

```sh
make          # builds build/libtemplate_interpreter_patch.{dylib,so} + build/Demo.class
make test     # java -Xint -agentpath:... -cp build Demo
make check    # asserts and prints PASS: template-interpreter-patch
```

## Verified on

macOS aarch64 (Sequoia) with SapMachine 26, Linux x86_64 with OpenJDK 25 (CI)
