# jni-field-read

JVMTI agent demo of JNI field read/write — the technique used throughout this
repository to bridge from a Java object reference to its native representation.

## What it demonstrates

**Read.** Every `java.lang.Thread` object contains a `long eetop` field that
holds the native `JavaThread*` pointer. Using `GetFieldID` and `GetLongField`,
any JVMTI agent can retrieve this pointer from a `jthread` and use it to inspect
HotSpot-internal thread state directly.

```
Java world                        Native world
┌──────────────────────────┐      ┌───────────────────────────────────┐
│  java.lang.Thread        │      │  JavaThread* (C++ HotSpot object) │
│    long eetop ───────────┼─────►│  _thread_state, _osthread, …      │
└──────────────────────────┘      └───────────────────────────────────┘
```

**Write.** `SetObjectField` overwrites the main thread's private `String name`
field directly (bypassing `Thread.setName`). `Demo.java` checks that
`Thread.currentThread().getName()` returns the new value and exits non-zero
otherwise — so the write is verified from the Java side.

The agent does both once, in its `VMInit` callback (which runs on the main
thread and receives it as a `jthread`):

1. `FindClass("java/lang/Thread")`.
2. `GetFieldID(cls, "eetop", "J")` + `GetLongField` → print the pointer and
   check it is non-null and 8-byte aligned.
3. `GetFieldID(cls, "name", "Ljava/lang/String;")` + `SetObjectField` →
   rename `main` to `jni-field-write`.

On `VMDeath` it writes the original name back. No JVMTI debugger APIs are used.

## Build & run

```sh
make          # builds build/libjni_field_read.{dylib,so} + build/Demo.class
make test     # runs the demo
make check    # asserts and prints PASS: jni-field-read
```

## Verified on

macOS aarch64 (Sequoia) with SapMachine 26,
Linux x86_64 (Ubuntu) with OpenJDK 25 (CI)
