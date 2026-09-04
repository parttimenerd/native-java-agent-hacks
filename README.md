# native-java-agent-hacks

> **⚠️ WARNING — DO NOT USE IN PRODUCTION**
>
> These agents manipulate undocumented, version-specific JVM internals
> (vtable slots, private symbols, Metaspace fields) that **will crash your JVM**
> if the slot numbers, struct offsets, or symbol names differ from the ones
> verified here. Every offset has been confirmed only on **SapMachine 25 aarch64
> macOS Sequoia**. On any other JVM build, version, OS, or architecture you are
> flying blind. This is research code — not a library, not a framework, not
> production software. If you are not comfortable reading `nm` output, aarch64
> disassembly, and HotSpot source, stop here.

Low-level JVM internals manipulation via JVMTI agents.
Each hack is self-contained in its own directory with a Makefile, a Java demo class, and CI-tested assertions.

**Platform verified on:** Apple Silicon (aarch64) · macOS Sequoia · SapMachine / OpenJDK 25

---

## How the Techniques Work

### 1. vtable patching (`hp::VtablePatch`)

Every C++ class with virtual methods has a *vtable* — a contiguous array of function
pointers in read-only memory. Each instance carries a hidden *vptr* (the first word of
the object) pointing into that array.

```
Object in heap:          vtable in __DATA_CONST:
┌─────────────────┐      ┌────────────────────────┐
│ vptr ──────────────→   │ [0] destructor         │
│ field1          │      │ [1] someVirtualMethod  │
│ field2          │      │ [2] anotherMethod ◄─── patch this
└─────────────────┘      └────────────────────────┘
```

On Apple Silicon, `__DATA_CONST` is patchable via Mach `vm_protect` (the same call
used by the JIT). Patching slot N redirects **all instances** of that class to your
replacement function. The `hotpatch.h` library handles the `vm_protect` dance.

### 2. Per-instance vtable swap (`hp::InstanceVtablePatch`)

To affect only one object without touching the shared vtable, we:
1. `malloc` a private copy of the original vtable
2. Patch the desired slot(s) in the copy
3. Atomically write the copy's address into the object's vptr field

All other instances keep pointing at the original vtable. Reverting swaps the vptr back.

### 3. `Method*` surgery (math-live)

For static Java methods (which have no vtable), we find the HotSpot `Method*` object
in Metaspace via `checked_resolve_jmethod_id`, then overwrite its
`_from_interpreted_entry` and `_i2i_entry` pointers to redirect the interpreter to a
hand-written aarch64 stub in an `mmap(MAP_JIT)` page.

Field offsets are read at agent load time from `gHotSpotVMStructs` — the same
introspection table used by async-profiler — making it version-independent.

### 4. JVMTI breakpoints + `ForceEarlyReturn` (math-random-override)

A simpler but slower technique: set a JVMTI breakpoint at bytecode index 0 of the
target method. The JVM calls your `Breakpoint` callback before executing any bytecode.
Call `ForceEarlyReturnDouble(thread, value)` to short-circuit the method entirely.
Overhead: ~10 µs per call. Only works in interpreted mode.

---

## Agents

| Directory | What it does | Technique | Risk |
|---|---|---|---|
| [hotpatch/](hotpatch/) | Header-only library used by all agents | Symbol scanning, `vm_protect`, vtable copy-on-write | — |
| [gc-toggle/](gc-toggle/) | Suppress / resume all G1 GC pauses | Patch 6 VM-op vtable slots via `vm_protect`; heap-copy `G1CollectedHeap` vptr | Heap exhaustion → OOM |
| [thread-hider/](thread-hider/) | Hide a Java thread from all monitoring tools | Per-object `JavaThread` vptr swap, slot 10 (`is_hidden_from_external_view`) | Wrong slot → crash |
| [thread-namer/](thread-namer/) | Give every thread a random adjective-noun name on every `name()` call | Per-object `JavaThread` vptr swap, slot 22 (`name()`) | `Thread.getName()` unaffected (reads Java field) |
| [math-random-override/](math-random-override/) | Make `Math.random()` deterministic | JVMTI breakpoint + `ForceEarlyReturnDouble` | ~10 µs/call overhead |
| [tty-hijack/](tty-hijack/) | Intercept all JVM diagnostic / tty output | Heap-copy vptr swap on `defaultStream`, patch `write()` slot | Deadlock if hook re-enters tty |
| [npe-stub/](npe-stub/) | Convert or suppress `NullPointerException` | Interpreter stub swap or in-place klass field surgery | Interpreter-only; klass bits version-specific |
| [gc-disabler/](gc-disabler/) | Suppress G1 GC permanently (prototype) | `G1CollectedHeap` vptr + `VM_G1CollectForAllocation` vtable | Heap exhaustion; no Java API to re-enable (see gc-toggle) |
| [math-live/](math-live/) | Interactive calculator + live browser UI for toggling `Method*` patches | `Method*` surgery via `gHotSpotVMStructs`; self-contained C++ HTTP server | Interpreter-only; ~5 µs/call |

---

## Building

**Requirements:** Apple Silicon macOS · SapMachine / OpenJDK 25 · Clang++ C++17 · Maven 3 (math-live only) · Node.js (math-live tests only)

```sh
# Build and test everything
make test

# Build and test one agent
cd gc-toggle && make test

# math-live (interactive demo)
cd math-live && make          # build jar + native agent
cd math-live && make run      # start REPL, open http://localhost:7654 in browser
cd math-live && make test     # Playwright browser tests (requires make run in another terminal)
```

---

## Running the Tests

```sh
# Python test suite (runs all agents, checks output)
pip install pytest
pytest tests/ -v

# Individual agent smoke tests via make
cd hotpatch           && make test
cd gc-toggle          && make test
cd thread-hider       && make test
cd math-random-override && make test
cd tty-hijack         && make test
cd npe-stub           && make test
cd gc-disabler        && make test
```

---

## Understanding the Vtable Slot Numbers

Slot numbers are JVM-version specific. To verify a slot before using it:

```sh
# Find the vtable symbol
nm -U $(java -XshowSettings:all -version 2>&1 | grep java.home | awk '{print $3}')/lib/server/libjvm.dylib \
  | grep '__ZTV25VM_G1CollectForAllocation'

# Disassemble the vtable to count slots
lldb -- /path/to/libjvm.dylib
(lldb) image lookup -s '__ZTV25VM_G1CollectForAllocation'
```

See [hotpatch/README.md](hotpatch/README.md) for the full methodology.

---

## License

MIT — see [LICENSE](LICENSE).

The technique ideas draw heavily from [async-profiler](https://github.com/jvm-profiling-tools/async-profiler)
and [meta-agent](https://github.com/parttimenerd/meta-agent).
