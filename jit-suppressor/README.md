# jit-suppressor

JVMTI agent that keeps named classes or methods out of the JIT at runtime —
`-XX:CompileCommand=exclude`, but switchable from Java while the program runs.

## Usage

```sh
make -C jit-suppressor            # build/libjit_suppressor.{so,dylib} + classes
java -agentpath:$PWD/jit-suppressor/build/libjit_suppressor.so \
     -cp jit-suppressor/build:app.jar com.example.Main
```

`JitSuppressor` (in `build/`) must be on the class path of the code that calls it:

```java
JitSuppressor.suppress("com/example/Foo");             // every method of Foo
JitSuppressor.suppress("com/example/Foo", "compute");  // every overload of Foo.compute
JitSuppressor.allow("com/example/Foo");                // undo both for Foo
JitSuppressor.isSuppressed("com/example/Foo");         // class-level suppression active?
```

- Class names use `/` separators (`com/example/Outer$Inner`).
- Classes that are not loaded yet are suppressed the moment they are loaded.
  An *already loaded* class is found with JNI `FindClass`, i.e. through
  `JitSuppressor`'s class loader; a loaded class that loader cannot see (one
  defined by a child loader) is not affected.
- Code that is already compiled keeps running until HotSpot deoptimises it;
  suppression stops *new* compilations (C1 and C2, including OSR).
- `null` arguments throw `NullPointerException`.
- Agent option: `quiet` / `verbose` (log level). Every action is logged, e.g.
  `jit-suppressor: marked not-compilable com/example/Foo.compute`.

`make -C jit-suppressor check` runs `JitSuppressorDemo` under
`-XX:+PrintCompilation`; `tests/agents/test_jit_suppressor.py` proves with
`-XX:+PrintCompilation` that suppressed methods are never compiled, that the
other methods still are, and that `allow()` lets the JIT back in.

## Technique

`CompileQueue::add()` is non-virtual (no vtable slot to patch), so the agent
uses HotSpot's own switch instead: `Method::set_not_compilable(reason,
CompLevel_all, report=false)`, found by demangled name. It sets the
*not C1 compilable* and *not C2 compilable* bits (`0x300`) in
`Method::_flags._status`, and `CompileBroker` then rejects every compile
request for that method.

- `jmethodID → Method*`: on JDK ≤ 25 a `jmethodID` is a `Method**`; on JDK 26+
  the agent calls `Method::resolve_jmethod_id` (probed at `VMInit`).
- Future classes: a `ClassPrepare` callback marks matching methods before
  they can run. The same callback binds `JitSuppressor`'s natives.
- `allow()` clears the two bits again — only on methods this agent marked —
  with an atomic `fetch_and`. `Method::_flags._status` is not exported in
  `gHotSpotVMStructs`, so its offset is derived at load time from exported
  neighbours (`hp::find_method_flags_offset`: `_intrinsic_id - 4`, cross-checked
  against `max(_access_flags, _vtable_index) + 4`); if the check fails the agent
  leaves the flags alone and `allow()` / the revert are disabled. No layout is
  hard-coded.

## Revert / cleanup

At `VMDeath` and in `Agent_OnUnload` the agent clears the not-compilable bits
on every method it marked (methods of unloaded classes are skipped), and
logs `VM shutting down (N method(s) marked not-compilable, M reverted)`.
There are no code or vtable patches.

## Why

Isolate an interpreter-vs-JIT difference, pin a suspect class to interpreted
mode while debugging, or measure the JIT's contribution to one class — without
restarting the JVM. (Or freeze one class in the interpreter while everything
else JITs around it.)

## Verified on

- SapMachine 25 · aarch64 · macOS Sequoia (also SapMachine 26: `resolve_jmethod_id` mode)
- SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
