# jni-field-read

JVMTI agent demo of JNI field read/write — the technique used throughout this
repository to bridge from a Java object reference to its native representation.

## What it demonstrates

Every `java.lang.Thread` object contains a package-private `long eetop` field
that holds the native `JavaThread*` pointer.  Using `GetFieldID` and
`GetLongField` from JNI, any JVMTI agent can retrieve this pointer and use it to
inspect or modify HotSpot-internal thread state directly.

```
Java world                        Native world
┌──────────────────────────┐      ┌───────────────────────────────────┐
│  java.lang.Thread        │      │  JavaThread* (C++ HotSpot object) │
│    private long eetop ───┼─────►│  _thread_state, _osthread, …      │
└──────────────────────────┘      └───────────────────────────────────┘
```

The agent:
1. Finds `java.lang.Thread` with `FindClass`.
2. Resolves the `eetop` field with `GetFieldID(cls, "eetop", "J")`.
3. Calls `GetCurrentThread` via JVMTI to get a `jthread` reference.
4. Reads the field with `GetLongField`.
5. Verifies the pointer is non-null and 8-byte aligned.

No JVMTI debugger APIs are used.  This is `eetop` specifically because it is the
canonical field documented in many HotSpot internals resources and stable across
JDK versions.

## Build & run

```sh
make check    # compiles agent + Demo.java, runs, prints PASS: jni-field-read
```

## Verified on

macOS aarch64 (Sequoia) with OpenJDK/SapMachine 21 and 25,
Linux x86_64 (Ubuntu 22.04) with OpenJDK 25
