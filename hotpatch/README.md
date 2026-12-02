# hotpatch

A single-header C++ library for hot-patching HotSpot JVM internals at runtime — without recompiling the JVM or attaching a debugger.

## Quick start

```cpp
#include "../../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include <jvmti.h>

using DoitFn = void(*)(void*);
static hp::AgentContext g_ctx("my-agent");
static DoitFn g_orig = nullptr;

static void my_hook(void* self) { g_orig(self); }

JNIEXPORT jint JNICALL
Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    // HP_SLOT discovers the vtable slot by scanning the live vtable at runtime.
    auto& p = g_ctx.patch_vtable(HP_SLOT(MyClass, doit), (DoitFn)my_hook);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = [](jvmtiEnv*, JNIEnv*) { g_ctx.revert_all(); };
    if (!hp::setup_events(jvmti, "my-agent", cbs, {JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) { g_ctx.revert_all(); }
```

For a complete working example, see [`hello-patch/`](../hello-patch/) — it patches
`G1CollectedHeap::name()` via `InstanceVtablePatch` in ~80 lines and is the
canonical starting point for new agents.

## Patch types

| Method | What it patches | `orig` type |
|--------|-----------------|-------------|
| `g_ctx.patch_vtable(HP_SLOT(Cls, method), hook)` | Shared vtable (all instances) | `void*` (cast to your fn type) |
| `patch.apply(obj, HP_SLOT_ARGS(Cls, method, const), hook)` | Single object's vptr (`InstanceVtablePatch`) | `void*` |
| `MethodEntryPatch::apply(mid, offsets, resolver, stub)` | Java method entry-points (`_i2i_entry` / `_from_interpreted_entry`) | — |

All patches are attempted even if earlier ones fail. Check `g_ctx.ok()` after all patches.

## Finding symbol names

```bash
# macOS
nm $(java -XshowSettings:all 2>&1 | grep 'java.home' | awk '{print $3}')/lib/server/libjvm.dylib \
    | grep -v ' U ' | c++filt | grep 'VM_HeapDumper::doit'

# Linux
nm -D /path/to/libjvm.so | c++filt | grep 'VM_HeapDumper::doit'
```

Vtable symbols start with `__ZTV` (macOS) or `_ZTV` (Linux).
Method symbols start with `__ZN` (macOS) or `_ZN` (Linux).

## Error handling

```cpp
auto& p = g_ctx.patch_vtable(HP_SLOT(MyClass, doit), (DoitFn)my_hook);
if (!g_ctx.ok()) {
    // g_ctx.ok() is false when any patch failed; last error is logged automatically.
    return JNI_ERR;
}
```

`AgentContext` destructor reverts all active patches unconditionally (RAII).

## Logging configuration

```bash
HOTPATCH_LOG=debug java -agentpath:./libmy_agent.dylib -version
```

Levels: `error` (0) | `warn` (0) | `info` (1, default) | `debug` (2) | `trace` (3)

Or from agent options string: `java -agentpath:./agent.dylib=verbose -version`

## Building

**CMake (recommended):**
```bash
cmake -B hotpatch/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -S hotpatch
cmake --build hotpatch/build
ctest --test-dir hotpatch/build -L standalone
```

**make (no CMake):**
```bash
make -C hotpatch/tests -f Makefile
```

## Platform notes

- macOS Apple Silicon: uses `vm_protect(RWX)` — `mprotect` is blocked by PPL for `__DATA_CONST`.
- aarch64: icache flush required after writing instructions (`sys_icache_invalidate` / `__builtin___clear_cache`).
- x86_64: 12-byte trampoline (`movabs rax, imm64; jmp rax`) + 4 NOP padding.
