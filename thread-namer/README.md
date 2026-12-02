# thread-namer

JVMTI agent that patches `JavaThread::name()` to return a fresh random
adjective-noun name on every call.

## Effect

```
"lanky-narwhal" #3 prio=5 tid=0x... waiting on condition
"lumpy-fossa" #14 daemon prio=10 tid=0x... waiting on condition
"drowsy-numbat" #15 daemon prio=8 tid=0x... in Object.wait()
"dopey-axolotl" #24 daemon prio=9 tid=0x... runnable
"plucky-potoo" #26 prio=5 tid=0x... waiting on condition
"spunky-pangolin" #27 prio=5 tid=0x... waiting on condition
```

Every call to `JavaThread::name()` rolls a new random name from a vocabulary
of 35 adjectives × 35 animals = 1225 combinations. Each call independently —
so if you run `jstack` twice, you get completely different names both times.

`Thread.getName()` is **unaffected** — that reads the Java object's `name`
field directly, bypassing the C++ virtual method entirely.

## What sees the random names

| Tool | Sees random names? |
|---|---|
| `jstack -l` | ✅ |
| `jcmd <pid> Thread.print` | ✅ |
| `kill -3` JVM thread dump | ✅ |
| JConsole / VisualVM thread panel | ✅ |
| JFR thread name | ✅ |
| JVMTI `GetThreadInfo` → `name` field | ✅ |
| `Thread.getName()` (Java API) | ❌ (unaffected) |
| `Thread.getAllStackTraces()` key set | ❌ (unaffected) |

## Technique: per-instance vtable swap

`JavaThread::name()` is a virtual method at vtable slot 22 (SapMachine 25
aarch64). Every `JavaThread` shares the same vtable in `__DATA_CONST`.

`hp::InstanceVtablePatch` (from `hotpatch.h`) makes a private `malloc`'d copy
of the vtable for each thread, patches slot 22 to point at `replacement_name`,
and atomically swaps the vptr in that `JavaThread` object. All other threads
keep their own separate patch (or the original vtable if unpatched).

`replacement_name` returns a pointer to a `thread_local` buffer:

```cpp
static const char* replacement_name(void* /*self*/) {
    static thread_local char buf[64];
    snprintf(buf, sizeof(buf), "%s-%s",
             k_adj[rand() % N_ADJ], k_noun[rand() % N_NOUN]);
    return buf;
}
```

The buffer is `thread_local` so concurrent callers on different threads don't
race. Callers (like `jstack`) copy the string immediately after the call.

## Build

```sh
make        # builds libthread_namer.dylib + ThreadNamer.class
```

## Run

```sh
# Rename all threads
java -agentpath:$PWD/libthread_namer.dylib -cp . ThreadNamer

# Rename only a specific thread by Java name
java -agentpath:$PWD/libthread_namer.dylib=main -cp . ThreadNamer
```

While the demo is sleeping, attach `jstack` or `jcmd <pid> Thread.print` to
see the random names live.

## Test

```sh
make test
```

Runs the demo and shows the first 30 lines of output. Look for thread names
like `"lanky-narwhal"` and `"grumpy-olm"` in the jcmd output.

## Notes

- `JavaThread::name()` vtable slot 22 is specific to SapMachine 25 aarch64.
  Verify with the slot-scanning script in `hotpatch/README.md` for other builds.
- `Thread.getName()` reads `java.lang.Thread.name` directly — no vtable
  involved, not affected by this agent.
- The `eetop` field used to get the native `JavaThread*` from a Java `Thread`
  object is an implementation detail of HotSpot, present since JDK 8.

## Verified on

SapMachine 25 · aarch64 · macOS Sequoia  
SapMachine 25 · x86_64 · Linux (Ubuntu 22.04)
