# gc-cause-logger

Starter experiment that proves a native agent is alive and can bridge GC-facing
JMX information back into Java without touching bytecode or using banned JVMTI
debugger APIs.

## What it does

At load time the agent registers a small JNI native method, `gcSummary()`. The
Java demo allocates memory, requests a few collections, then asks the native
bridge for a GC summary. The native side calls back into standard JDK
`ManagementFactory.getGarbageCollectorMXBeans()` / `GarbageCollectorMXBean`
methods and returns a compact summary string containing collector names and
aggregate collection counts.

This is intentionally a **starter**, not deep HotSpot interception. It is a
safe scaffold for future work around GC-cause observation while staying inside
repo policy.

## Technique

- JVMTI agent bootstrap
- JNI `RegisterNatives` bridge
- Standard Java management beans queried from native code
- `VMDeath` callback and unload/removal bookkeeping for clean shutdown

## Why this exists

The target directory was empty. Rather than invent unsupported low-level GC
cause interception, this starter gives the repo a real, runnable experiment
with a native bridge and a behavioral assertion.

## Building and testing

```sh
make -C experiments/gc-cause-logger all
make -C experiments/gc-cause-logger test    # DEMO-PASS on success
make -C experiments/gc-cause-logger check   # PASS: gc-cause-logger
```

## Verified on

- 🍎 OpenJDK 25 / SapMachine 25, aarch64 macOS Sequoia

## Limitations

- Uses GC MXBeans, so it reports collector names/counts, not internal HotSpot
  `GCCause` enums.
- `System.gc()` is only a convenient trigger in the demo; production collectors
  may coalesce or ignore requests.