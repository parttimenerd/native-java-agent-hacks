# redefine-watcher

Policy-sentinel starter for the repo’s “no Java-visible bytecode changes” rule.

## What it does

This experiment does **not** attempt class redefinition or retransformation.
Those mechanisms are banned by repo policy. Instead, the agent proves it is
alive by observing ordinary class-load / class-prepare activity and exposing a
native summary back to Java. The summary explicitly reports
`policy=no-redefine` so the experiment documents the constraint rather than
pretending to watch unsupported behavior.

## Why it is a starter, not a fake watcher

True “watch redefine/retransform” behavior would revolve around the same banned
mechanisms this repo refuses to use. So the honest, compliant version is a
sentinel that:

- boots as a JVMTI agent,
- sees classes loading and preparing,
- surfaces native state to Java, and
- advertises the policy boundary clearly.

That keeps the empty directory useful without normalizing forbidden APIs.

## Technique

- JVMTI `ClassLoad` / `ClassPrepare`
- JNI `RegisterNatives`
- `VMDeath` callback and unload/removal cleanup for clean state reset

## Building and testing

```sh
make -C experiments/redefine-watcher all
make -C experiments/redefine-watcher test    # DEMO-PASS on success
make -C experiments/redefine-watcher check   # PASS: redefine-watcher
```

## Verified on

- 🍎 OpenJDK 25 / SapMachine 25, aarch64 macOS Sequoia

## Limitations

- This intentionally does not observe `RedefineClasses` / `RetransformClasses`.
- It is a starter scaffold for future compliant class-lifecycle experiments.