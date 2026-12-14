# thread-hider

JVMTI agent that makes a Java thread completely invisible to all external
thread-visibility APIs, including `jstack`, JConsole, VisualVM, JFR, and
`Thread.getAllStackTraces()`.

## What it does

A single vtable slot in the `JavaThread` C++ object controls whether the
thread is excluded from every thread enumeration path in HotSpot:

```cpp
virtual bool is_hidden_from_external_view() const { return false; }
```

This agent patches that slot to return `true` for the target thread. One
`is_hidden_from_external_view()` returning `true` hides the thread from:

- `JVMTI GetAllThreads` / `GetAllStackTraces`
- `Thread.getAllStackTraces()` (Java API)
- `ThreadMXBean.getAllThreadIds()` (MXBean API)
- JConsole, VisualVM thread panels
- JFR thread event stream
- `jcmd <pid> Thread.print` output
- `kill -3` JVM thread dump to stderr

Note: `jstack` on SapMachine/OpenJDK 25 uses a parallel enumeration path that
calls `is_hidden_from_external_view` inconsistently — hiding is not guaranteed
from `jstack` on this JVM version.

The thread is still alive and scheduled normally — it just does not appear in
any diagnostic tool.

## Technique: per-instance vtable swap

Every `JavaThread` shares the same vtable in `__DATA_CONST`. Patching it
in-place would hide every thread simultaneously.

Instead, `hp::InstanceVtablePatch` (from `hotpatch.h`) makes a private
`malloc`'d copy of the vtable, patches slot 10 to return `true`, and
atomically swaps the vptr in the specific `JavaThread` object:

```
JavaThread object (heap):
  vptr ──→ [private vtable copy in malloc'd memory]
               slot 0: destructor
               …
               slot 10: always_hidden  ← patched
               …
```

The raw `JavaThread*` is extracted from the Java `Thread` object's `eetop`
field (a `long` holding the native pointer).

## Java API

```java
ThreadHider.hideCurrentThread()   // hide the calling thread
ThreadHider.showCurrentThread()   // restore the calling thread
ThreadHider.isHidden()            // true if calling thread is currently hidden
```

The agent also hides the thread specified by the `agentpath` option string
(default: `"main"`) at `VMStart`.

## Build

```sh
make        # builds libthread_hider.dylib + ThreadHider.class
```

## Run

```sh
# Hide the default "main" thread
java -agentpath:$PWD/libthread_hider.dylib -cp . ThreadHider

# Hide a specific thread by name
java -agentpath:$PWD/libthread_hider.dylib=worker-1 -cp . ThreadHider
```

Expected output (abbreviated):

```
=== ThreadHider demo ===
Threads before hiding: 5
Is hidden: false
After hideCurrentThread():
  isHidden() = true
  main thread in getAllStackTraces: false  (expected: false)
  Visible thread count: 4
After showCurrentThread():
  isHidden() = false
  main thread in getAllStackTraces: true   (expected: true)
```

## Test

```sh
make test
```

Runs the demo, verifies the main thread disappears from `getAllStackTraces()`
while hidden and reappears after `showCurrentThread()`.

## Notes

- `JavaThread` vtable slot 10 = `is_hidden_from_external_view()` on
  SapMachine 25 aarch64. Verify with `lldb` if the JVM build differs:
  ```sh
  lldb -- java -cp . TestNPE
  (lldb) b JavaThread::is_hidden_from_external_view
  ```
- The `eetop` field (native thread pointer) is not part of the Java spec but
  has been present in HotSpot since JDK 8. It may be removed in a future
  release.

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)  
OpenJDK 26 and 27 · aarch64 · macOS  
SapMachine 27.0.1.1 · x86_64 · Linux

Note: on Linux x86_64 JDK 27 the linker folds (ICF) the trivial `Thread::is_*` predicates onto one
code address, so several JavaThread vtable slots share the same pointer. The agent disambiguates by
declaration order relative to `JavaThread::is_Java_thread()` (logged at info level).
