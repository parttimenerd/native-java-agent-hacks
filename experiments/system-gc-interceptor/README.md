# system-gc-interceptor

JVMTI agent that intercepts Java-level `System.gc()` and `Runtime.gc()` by
patching HotSpot `Method*` interpreter entry points, without bytecode changes
or JVMTI debugger APIs.

## Technique

This experiment uses sanctioned `Method*` surgery:

1. Read `Method::_i2i_entry` and `_from_interpreted_entry` offsets at load time
   from `gHotSpotVMStructs`
2. Resolve `jmethodID -> Method*` via the private HotSpot symbol
   `Method::checked_resolve_jmethod_id`
3. Replace both entry pointers for:
   - `java/lang/System.gc:()V`
   - `java/lang/Runtime.gc:()V`
4. Point them at tiny hand-written aarch64 leaf stubs that increment counters
   and immediately return `void`
5. Allocate the executable stub page through the shared `hotpatch/jit_memory.h`
   helper so Apple Silicon JIT write-protection is handled consistently

Patch installation is deferred until `VMInit` / `ClassPrepare`, not performed
inside `Agent_OnLoad`, so the agent does not depend on unsafe early bootstrap
JNI thread attachment.

Because these are interpreter dispatch entries, the original bytecode stream is
unchanged and repo policy is satisfied.

## Demo

The demo runs under `-Xint`, calls both `System.gc()` and `Runtime.getRuntime().gc()`,
then asserts:

- each method was intercepted exactly once
- aggregate GC collection counts did not increase

## Building and testing

```sh
make -C experiments/system-gc-interceptor all
make -C experiments/system-gc-interceptor test    # DEMO-PASS on success
make -C experiments/system-gc-interceptor check   # PASS: system-gc-interceptor
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia
- 🐧 SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)

## Limitations

- Interpreter-only: the demo forces `-Xint` because compiled call sites may
  bypass `_from_interpreted_entry` / `_i2i_entry`
- This intercepts Java API calls only; `jcmd GC.run` remains a separate dcmd
  path (see `experiments/dcmd-policy` for the corresponding
  operator-path policy agent)
- The replacement stub is currently implemented only for aarch64 macOS