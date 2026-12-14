# suspend-immunity

JVMTI agent that makes a chosen Java thread immune to JVMTI `SuspendThread`
— debuggers and profilers can no longer pause it. (Suspend calls on the
immune thread return `JVMTI_ERROR_THREAD_SUSPENDED` on SapMachine 25 — the
no-op is caller-visible, see Limitations.)

## Technique

Patches `SuspendThreadHandshake::do_thread()` (vtable slot 0) — the single
dispatch point through which **every** JVMTI suspend request is delivered.
The handshake executes *on the target thread* at its next safepoint poll;
the stock implementation marks the thread suspended and spins until
`ResumeThread` arrives.

Our replacement compares the target against a "protected" `JavaThread*`
(captured from the `eetop` field of a `java.lang.Thread` — the one
AGENTS.md-sanctioned field-name access) and silently **drops** the handshake
for that one thread; the thread keeps running. The JVMTI caller observes the
no-op as `JVMTI_ERROR_THREAD_SUSPENDED` (the op reports `did_suspend() ==
false`).

JVM-internal machinery (GC, JFR, attach) never uses this handshake — only
JVMTI `SuspendThread`/`SuspendThreadList` does — so the VM stays healthy.

## Demo

Two spinning worker threads; one is marked immune. The harness suspends both
via JVMTI — the normal worker freezes, the immune one keeps ticking.

## Building and testing

```sh
make -C experiments/suspend-immunity all
make -C experiments/suspend-immunity test    # DEMO-PASS on success
make -C experiments/suspend-immunity check   # PASS: suspend-immunity
```

## Verified on

- 🍎 SapMachine 25, aarch64 macOS Sequoia
- 🐧 SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
- 🍎 SapMachine 24, aarch64 macOS Sequoia (same slot layout — auto-verify passes)
- 🍎 SapMachine 21, aarch64 macOS Sequoia (same slot layout — auto-verify passes)
- 🍎 OpenJDK 26, aarch64 macOS (renamed `SuspendThreadHandshakeClosure`)

## Limitations

- The demo requests the `can_suspend` JVMTI capability, an opt-in "this is
  about debugger suspension" declaration.
- Immunity is selective per thread — VM-internal handshakes
  (`AsyncExceptionHandshake`, GC barriers) are untouched.
- **Caller-visible (not stealth) on SapMachine 25:** suspending the immune
  thread returns `JVMTI_ERROR_THREAD_SUSPENDED (14)` — the dropped handshake
  leaves `SuspendThreadHandshake::did_suspend()` false, so the JVMTI caller
  sees its request had no effect (`ResumeThread` likewise returns
  `THREAD_NOT_SUSPENDED (13)`). A debugger can notice; the "returns
  `JVMTI_ERROR_NONE`" illusion does not hold on this JVM.
- **Self-suspend bypasses immunity:** `SuspendThread(Thread.currentThread())`
  short-circuits the handshake in `HandshakeState::suspend` (`_handshakee ==
  self` → direct `do_self_suspend()`), so an immune thread can suspend
  *itself*. Immunity covers suspension by *other* callers only.
- **Immune-thread death auto-clears immunity** via JVMTI `ThreadEnd` (the dying
  thread's JavaThread is still alive then) — without this, `g_immune` went
  stale and any later thread whose JavaThread recycled the freed address was
  spuriously immune (measured ~0.4-0.5% of churned threads pre-fix).
- **JDK ≥ 26:** the class was renamed to `SuspendThreadHandshakeClosure`;
  the agent probes which vtable symbol the running libjvm exports and patches
  that one (`slots.h` holds both descriptors). On JDK 28+ `do_thread()` is
  defined inline (no method symbol to verify the slot against), so the agent
  falls back to patching slot 0 of the `SuspendThreadHandshakeClosure` vtable
  without verification — untested on a real JDK 28 build.
