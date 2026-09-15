# suspend-immunity

JVMTI agent that makes a chosen Java thread immune to JVMTI `SuspendThread`
— debuggers and profilers can no longer pause it, while `SuspendThread`
still returns `JVMTI_ERROR_NONE` to the caller.

## Technique

Patches `SuspendThreadHandshake::do_thread()` (vtable slot 0) — the single
dispatch point through which **every** JVMTI suspend request is delivered.
The handshake executes *on the target thread* at its next safepoint poll;
the stock implementation marks the thread suspended and spins until
`ResumeThread` arrives.

Our replacement compares the target against a "protected" `JavaThread*`
(captured from the `eetop` field of a `java.lang.Thread` — the one
AGENTS.md-sanctioned field-name access) and silently **drops** the handshake
for that one thread. JVMTI callers believe the suspend succeeded; the thread
keeps running.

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
- 🍎 SapMachine 24, aarch64 macOS Sequoia (same slot layout — auto-verify passes)
- 🍎 SapMachine 21, aarch64 macOS Sequoia (same slot layout — auto-verify passes)

## Limitations

- The demo requests the `can_suspend` JVMTI capability, an opt-in "this is
  about debugger suspension" declaration.
- Immunity is selective per thread — VM-internal handshakes
  (`AsyncExceptionHandshake`, GC barriers) are untouched.
- **JDK ≥ 26 port needed (source-verified against jdk-28+13):** the class was
  renamed to `SuspendThreadHandshakeClosure`
  (`__ZTV29SuspendThreadHandshakeClosure`) and `do_thread()` now delegates to
  `SuspendResumeManager::suspend_with_handshake()`. The current descriptor's
  symbol will not resolve on those builds — add a version-aware descriptor
  to port.
