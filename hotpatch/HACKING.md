# hotpatch — contributor notes

## Architecture overview

`hotpatch.h` is organized in seven sections:

1. **Logging** — `g_log_level`, `parse_log_level()`, `HP_ERR`/`HP_INFO`/`HP_DBG`/`HP_TRACE` macros, optional spdlog backend.
2. **Symbol scanning** — `find_symbol()` with open-addressing FNV-1a cache. Walks Mach-O LC_SYMTAB (macOS) or ELF DT_GNU_HASH (Linux).
3. **Page protection** — `make_writable()`, `make_text_writable()`, `restore_protection()`. Platform-specific: `vm_protect` on macOS, `mprotect` on Linux.
4. **Vtable scanning** — `VtableSlot` descriptor, `scan_vtable_base()`, `find_vtable_slot()`.
5. **Patch types** — `VtablePatch<Fn>`, `InlinePatch<Fn>`, `InstanceVtablePatch`. All inherit `detail::PatchBase`.
6. **AgentContext** — RAII factory; owns `detail::PatchBase*[]`, reverts on destruction.
7. **Registry + logging** — `detail::PatchRegistry` (global, mutex-protected), `log_patch_inventory()`.

Data flow from `AgentContext::patch_vtable<Fn>(lib, vtable_sym, method_sym, replacement)`:
```
find_symbol(lib, vtable_sym)      → vtable address
find_symbol(lib, method_sym)      → method address
scan_vtable_base(vtable+2, method)→ slot index
make_writable(vtable[slot])       → page RWX
atomic_store_ptr(slot, replacement)
restore_protection(slot, RX)
registry_add(...)
```

## Platform branch strategy

**macOS (vm_protect):** `__DATA_CONST` is managed by the PPL (Page Protection Layer) on Apple Silicon. POSIX `mprotect()` fails with `EPERM`; Mach `vm_protect()` succeeds because the process has the `com.apple.security.cs.allow-jit` entitlement (granted to JVM processes for their JIT compiler). We use `vm_protect(RWX)` rather than `vm_protect(RW)` to avoid stripping execute from the 16KB hardware page granule, which would SIGBUS adjacent functions.

**Linux (mprotect):** Standard `mprotect(PROT_READ|PROT_WRITE|PROT_EXEC)`. Falls back to `mprotect(PROT_READ|PROT_WRITE)` for __DATA_CONST pages (no execute needed there).

**aarch64 icache:** After writing instructions (InlinePatch trampoline/bounce), `sys_icache_invalidate()` on macOS, `__builtin___clear_cache()` on Linux. Required because Harvard-style caches don't snoop the D-cache from the I-cache.

## Adding a new agent

1. Create `experiments/<name>/` directory.
2. Add `<name>.cpp` with:
   ```cpp
   #include "../../hotpatch/hotpatch.h"
   #include <jvmti.h>

   using DoitFn = void(*)(void*);
   static hp::AgentContext g_ctx("my-agent");
   static DoitFn g_orig = nullptr;
   static jvmtiEnv* g_jvmti = nullptr;

   static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) { g_ctx.revert_all(); }

   static void JNICALL my_hook(void* self) {
       // Do work, then call original:
       g_orig(self);
   }

   extern "C" JNIEXPORT jint JNICALL
   Agent_OnLoad(JavaVM* vm, char* options, void*) {
       hp::g_log_level = hp::parse_log_level(options);
       if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

       static const hp::VtableSlot MY_SLOT = {
           "libjvm", "__ZTV...", "_ZN...4doitEv", "MyClass::doit()"
       };
       auto& p = g_ctx.patch_vtable<DoitFn>(
           MY_SLOT.lib, MY_SLOT.vtable_sym, MY_SLOT.method_sym, my_hook);
       if (!g_ctx.ok()) return JNI_ERR;
       g_orig = p.orig;

       jvmtiEventCallbacks cbs{};
       cbs.VMDeath = cb_vm_death;
       g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
       g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
       return JNI_OK;
   }
   ```
3. Copy a `Makefile` from an existing experiment. Run with `HOTPATCH_LOG=debug` to verify symbols resolve.
4. Find symbol names with `nm $(java -XshowSettings:all 2>&1 | grep 'java.home' | awk '{print $3}')/lib/server/libjvm.dylib | c++filt | grep 'ClassName::method'`.

## Adding a new architecture

Checklist for adding support for a new CPU architecture (e.g., RISC-V):
1. `make_text_writable`: ensure the mprotect/vm_protect call works for text pages.
2. `InlinePatch::_write_trampoline`: write architecture-specific 16-byte trampoline sequence.
3. `InlinePatch::_write_bounce`: write bounce stub (saved bytes + jump to fn+16).
4. `InlinePatch::_check_min_size`: add early-return/branch detection for the new ISA.
5. Icache flush: call the appropriate `__builtin___clear_cache` or architecture-specific instruction.
6. Add a CI runner for the new architecture in `.github/workflows/hotpatch-tests.yml`.

## Running tests locally

```bash
# Normal build + standalone tests
cmake -B hotpatch/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -S hotpatch
cmake --build hotpatch/build
ctest --test-dir hotpatch/build -L standalone --output-on-failure

# ASan/UBSan build
cmake -B hotpatch/build-san -G Ninja -DCMAKE_BUILD_TYPE=Debug -DHP_SANITIZE=ON -S hotpatch
cmake --build hotpatch/build-san
ctest --test-dir hotpatch/build-san -L standalone --output-on-failure

# Agent tests (requires JVM)
ctest --test-dir hotpatch/build -L agent --output-on-failure

# Benchmark
make -C hotpatch bench
```

## Symbol cache internals

`find_symbol` uses a fixed open-addressing hash table (`detail::g_sym_cache`, 512 slots). Keys are FNV-1a-64 of `lib_substr + sym_name`; values are the runtime address or the `kSymNotFoundVal` sentinel (1) for cache misses. Load factor stays under 25% for any realistic agent workload. The cache is not thread-safe for concurrent writes — call `find_symbol` from a single thread at startup (normal Agent_OnLoad usage satisfies this).

## Patch registry internals

`detail::g_registry()` is a process-global singleton (`PatchRegistry`) holding up to 64 `PatchRecord` entries. Protected by `std::mutex`. Each entry records: type (Vtable/Inline/Instance), active flag, symbol name, slot_ptr (used as deactivation key), orig_addr, repl_addr. `log_patch_inventory()` snapshots the registry under the lock, then logs outside it (avoids holding a spinlock while spdlog acquires its own mutex).

## Known limitations

- **Bounce stub size**: 32 bytes (saved 16 + trampoline 16). Functions shorter than 16 bytes (RET at byte 0) are rejected by `_check_min_size`.
- **64-patch limit**: `AgentContext` holds at most 64 patches. The 65th patch intentionally leaks (programming error; logs HP_ERR).
- **No Windows support**: `vm_protect`/`mprotect` abstractions don't include Windows VirtualProtect.
- **Signal handler constraints**: `log_patch_inventory` acquires a mutex — not safe from async signal handlers. `find_symbol` uses static data with no lock — also not safe from signal handlers.
- **spdlog format strings**: The fprintf backend uses `%`-style format strings; the spdlog backend uses `{}`-style. Defining `HP_USE_SPDLOG` without migrating call sites produces un-interpolated log messages.
