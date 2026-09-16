# jfr-start-policy-guard

JVMTI agent that refuses operator-triggered `jcmd JFR.start` requests.

## Technique

Uses a sanctioned shared-vtable hook on the concrete `JfrStartFlightRecordingDCmd`
vtable.

On this JVM build the class inherits `execute(DCmdSource, JavaThread*)` from
`JfrDCmd`, but still has its own vtable, so we can patch the operator-facing
command surface directly. The replacement logs the denied request and returns
without forwarding to the real recorder logic.

This is a deliberately conservative first policy step: deny dynamic recording
creation while leaving other JVM behavior alone.

## Demo

Self-invokes `jcmd <pid> JFR.start name=blockedByPolicy duration=5s` and proves
the command reports success to the caller while the agent's native counter shows
it was dropped by policy.

## Build / run

```sh
make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/experiments/jfr-start-policy-guard clean all check
```

## Verified on

- SapMachine 25, aarch64 macOS Sequoia

## Limitations

- This MVP is deny-all for `JFR.start`; it does not yet parse individual
  arguments like duration, filename, or disk mode
- `JFR.configure` / `JFR.dump` / `JFR.stop` are not blocked by this guard
- The current UX intentionally mirrors other dcmd guards in this repo: caller sees
  successful command completion while the guarded action is suppressed