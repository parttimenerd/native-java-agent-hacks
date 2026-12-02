# method-call-counter

JVMTI agent that counts calls to arbitrary Java methods — **without** JVMTI
breakpoints, `Instrumentation`, or bytecode changes — by patching each target
method's `_i2i_entry` with a tiny aarch64 *counting forwarder* stub.

## Technique

For every `method=pkg.Class.name` option (repeatable, comma-separated):

1. Resolve `jmethodID → Method*` via `Method::checked_resolve_jmethod_id`.
2. Find `Method::_i2i_entry`'s offset at runtime from `gHotSpotVMStructs`.
3. Emit a per-method stub into an RWX JIT page:

   ```asm
   sub  sp, sp, #16
   stp  x16, x17, [sp]      ; save rscratch1/2
   ldr  x17, [lit_counter]
   mov  x16, #1
   stadd x16, [x17]         ; relaxed atomic increment (ARMv8.1 LSE)
   ldp  x16, x17, [sp]
   add  sp, sp, #16
   ldr  x17, [lit_forward]
   br   x17                 ; tail-call the ORIGINAL _i2i_entry
   ```

   `x16/x17` are HotSpot's scratch registers (dead at every call boundary),
   saved and restored regardless. The real method always executes.
4. Atomically swap `Method::_i2i_entry` → stub.

Only `_i2i_entry` is patched: HotSpot's own `_from_interpreted_entry` stub and
the JIT c2i adapters load `_i2i_entry` out of the `Method*`, so one slot covers
both interpreter→interpreter and compiled→interpreted dispatch.

To keep counting exact beyond the compile threshold, targets are additionally
marked not compilable via `Method::set_not_compilable` — the callee keeps
running interpreted (through the forwarder) even when its *callers* are fully
JIT-compiled (they arrive through c2i adapters). That alone is not enough:
C1/C2 (including OSR compiles of hot caller loops) will happily *inline* a
not-compilable callee, and an inlined body never reads `_i2i_entry` — calls
would silently go uncounted. The agent therefore also sets the target's
`MethodFlags` `dont_inline` bit (bit 12 of the `u4 _status` word), which both
C1 and C2 refuse to inline. All patches — including the flag bits — are
reverted on `VMDeath` / `Agent_OnUnload`.

## Run

```
make test
# or manually:
java -agentpath:$PWD/libmethod_call_counter.dylib=method=Demo.work1,method=Demo.work2 \
     -cp . Demo
```

Expected:

```
summary: METHOD-COUNTER Demo.work1=3 Demo.work2=5000 total=5003
DEMO-PASS
```

`work2` runs 5000 times — well past C1 compile thresholds — and the count is
still exact because `Demo.work2` itself never compiles.

## Limitations

- aarch64 only; requires ARMv8.1 LSE (`stadd`). On non-aarch64 or pre-LSE CPUs
  the agent loads but stays disabled (demo prints `SKIP-ARCH`).
- Native / abstract methods must not be targeted (no generic `_i2i_entry`);
  the agent rejects them.
- Overloaded methods: the first matching name is patched.
- Calls while a target runs fully compiled bypass the counter;
  `set_not_compilable` prevents exactly that.
- The stub cost is ~10 instructions per call on interpreted paths.

Verified on: SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
