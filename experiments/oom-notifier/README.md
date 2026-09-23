# oom-notifier

Starter experiment that uses the legitimate JVMTI `EXCEPTION` event to observe
`OutOfMemoryError` creation and expose a native-side counter back to Java.

## What it does

The Java demo intentionally allocates until it hits `OutOfMemoryError`. The
agent subscribes to `JVMTI_EVENT_EXCEPTION`, checks whether the thrown object is
an instance of `java/lang/OutOfMemoryError`, increments an atomic counter, and
logs the observation. A tiny JNI bridge then returns that count to Java so the
demo can assert the event really fired.

This follows the same repo policy rationale as `npe-stub`: `EXCEPTION` is a
standard JVMTI event, not a banned debugger API.

## Technique

- JVMTI `can_generate_exception_events`
- `JVMTI_EVENT_EXCEPTION`
- JNI `RegisterNatives` for reading native state
- `VMDeath` callback and unload/removal cleanup/reset

## Building and testing

```sh
make -C experiments/oom-notifier all
make -C experiments/oom-notifier test    # DEMO-PASS on success
make -C experiments/oom-notifier check   # PASS: oom-notifier
```

## Verified on

- 🍎 OpenJDK 25 / SapMachine 25, aarch64 macOS Sequoia

## Limitations

- Counts observed thrown `OutOfMemoryError` instances; it does not intercept or
  alter delivery.
- Low-memory timing is JVM/collector dependent, so the demo uses a small heap to
  make the event deterministic.