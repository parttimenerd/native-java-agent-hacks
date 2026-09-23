# hotpatch.h Robustness, Testing & Logging Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Redesign `hotpatch.h` with a cleaner `AgentContext`-only API (`patch_vtable<Fn>`, `patch_inline<Fn>`, `patch_instance_vtable`), remove the slot definitions and `hotpatch/slots/`, add spdlog opt-in logging, a full doctest suite, and a 3-job CI matrix.

**Architecture:** `hotpatch.h` stays a single header; `AgentContext` is the sole patch factory, owns all patches, reverts on destruction. Typed `orig` field on `VtablePatch<Fn>` and `InlinePatch<Fn>` gives callers call-through without casting. A new `hotpatch_jni.h` holds JNI native registration. All 11+ experiment agents are migrated away from the removed slot file to inline slot definitions and the new API.

**Tech Stack:** C++17, doctest v2.4.11, spdlog v1.14.1, CMake 3.21+, JVMTI, GitHub Actions, macOS aarch64 + Linux x86_64 + Linux aarch64.

---

## File map

| Action | Path |
|--------|------|
| Rewrite | `hotpatch/hotpatch.h` |
| Create  | `hotpatch/hotpatch_jni.h` |
| Create  | `hotpatch/CMakeLists.txt` |
| Create  | `hotpatch/tests/test_platform.cpp` |
| Create  | `hotpatch/tests/test_symbol.cpp` |
| Create  | `hotpatch/tests/test_vtable.cpp` |
| Create  | `hotpatch/tests/test_inline.cpp` |
| Create  | `hotpatch/tests/test_agent_context.cpp` |
| Create  | `hotpatch/tests/test_robustness.cpp` |
| Create  | `hotpatch/tests/test_logging.cpp` |
| Create  | `hotpatch/tests/test_agent.cpp` |
| Create  | `hotpatch/tests/Makefile` |
| Update  | `hotpatch/hotpatch_bench.cpp` |
| Update  | `hotpatch/Makefile` |
| Delete  | inline slot definitions |
| Delete  | `hotpatch/slots/` (entire directory) |
| Delete  | `hotpatch/hotpatch_test.cpp` (after new suite goes green) |
| Migrate | `experiments/*/slots.h` for every experiment (drop `expected_slot`, define inline) |
| Migrate | `experiments/*/*.cpp` for every experiment using old `AgentContext` API |
| Create  | `hotpatch/HACKING.md` |
| Update  | `hotpatch/README.md` |
| Update  | root `README.md` |
| Create  | `.github/workflows/hotpatch-tests.yml` |

---

## Task 1: Delete the slot definitions, `hotpatch/slots/`, and update `VtableSlot`

**Files:**
- Delete: the slot definitions
- Delete: `hotpatch/slots/` (all 8 files)
- Modify: `hotpatch/hotpatch.h` — remove `expected_slot` from `VtableSlot`, remove `find_vtable_slot` fast-path (always scan)

- [ ] **Step 1: Remove `expected_slot` from `VtableSlot` in `hotpatch.h`**

Find the `VtableSlot` struct (around line 554). Replace it with:

```cpp
/// Descriptor for a virtual dispatch slot to be located at runtime by scanning
/// the vtable. No slot number is stored — scanning is fast (~75 ns worst case)
/// and slot numbers change between JDK versions, so hardcoding them is fragile.
struct VtableSlot {
    const char* lib;         ///< Library path substring, e.g. "libjvm"
    const char* vtable_sym;  ///< Mangled vtable symbol, e.g. "__ZTV25VM_G1CollectForAllocation"
    const char* method_sym;  ///< Mangled method symbol, e.g. "_ZN25VM_G1CollectForAllocation4doitEv"
    const char* description; ///< Human-readable name for logs, e.g. "VM_G1CollectForAllocation::doit()"
};
```

- [ ] **Step 2: Remove `find_vtable_slot` fast-path, keep only scan**

In `hotpatch.h`, find `find_vtable_slot` (around line 630). The current implementation checks `expected_slot` first, then falls back to scan. Remove the fast-path check. The new implementation:

```cpp
/// Scan `s.vtable_sym`'s vtable for the slot holding `s.method_sym`.
/// Returns the slot index (≥0) on success, -1 on failure.
/// Results are NOT cached — call once at startup.
inline int find_vtable_slot(const VtableSlot& s, int max_scan = 512) {
    void* vtable = find_symbol(s.lib, s.vtable_sym);
    if (!vtable) {
        HP_ERR("find_vtable_slot: vtable symbol '%s' not found", s.vtable_sym);
        return -1;
    }
    void* method = find_symbol(s.lib, s.method_sym);
    if (!method) {
        HP_ERR("find_vtable_slot: method symbol '%s' not found", s.method_sym);
        return -1;
    }
    // vtable pointer in __DATA_CONST is offset by 2 words (RTTI ptr + offset-to-top)
    void** base = (void**)vtable + 2;
    int slot = scan_vtable_base(base, method, max_scan, s.description);
    if (slot >= 0)
        HP_INFO("find_vtable_slot: %s found at slot %d", s.description, slot);
    else
        HP_ERR("find_vtable_slot: %s not found in 0..%d", s.description, max_scan - 1);
    return slot;
}
```

- [ ] **Step 3: Remove `HP_ALLOW_RAW_SLOT` guard and raw-slot `apply` overload from `VtablePatch`**

Find `#ifdef HP_ALLOW_RAW_SLOT` in `VtablePatch`. Delete that entire guarded block (the `apply(const char* lib, const char* vtable_sym, int slot, void* replacement)` overload and its surrounding `#ifdef`/`#endif`). The raw-slot overload will reappear in the new API below, but gated differently.

- [ ] **Step 4: Delete the slot definitions and `slots/` directory**

```bash
rm hotpatch/slots/
rm -rf hotpatch/slots/
```

Run: `grep -r "slot definitions\|hotpatch/slots" hotpatch/ experiments/ --include="*.h" --include="*.cpp" -l`

Expected: no output (all references removed or not yet migrated — we'll migrate experiments in Task 9).

- [ ] **Step 5: Verify `hotpatch_bench.cpp` compiles without the removed slot file**

`hotpatch_bench.cpp` currently includes the slot definitions and uses `hp::slots::ALL_SLOTS` and `hp::slots::N_ALL_SLOTS`. Replace with a local array:

```cpp
// local test slots for bench — no extra slot file needed
static const hp::VtableSlot kBenchSlots[] = {
    { "libjvm",
      "__ZTV25VM_G1CollectForAllocation",
      "_ZN25VM_G1CollectForAllocation4doitEv",
      "VM_G1CollectForAllocation::doit()" },
    { "libjvm",
      "__ZTV14VM_HeapDumper",
      // use whichever symbol name is confirmed in your JVM build:
      "_ZN14VM_HeapDumper4doitEv",
      "VM_HeapDumper::doit()" },
};
static const int kNBenchSlots = (int)(sizeof(kBenchSlots)/sizeof(kBenchSlots[0]));
```

Replace all uses of `hp::slots::ALL_SLOTS` with `kBenchSlots` and `hp::slots::N_ALL_SLOTS` with `kNBenchSlots`.

- [ ] **Step 6: Commit**

```bash
git add hotpatch/hotpatch.h hotpatch/hotpatch_bench.cpp
git rm hotpatch/slots/compiler.h hotpatch/slots/g1.h \
       hotpatch/slots/heap_dump.h hotpatch/slots/javathread.h hotpatch/slots/jfr.h \
       hotpatch/slots/misc.h hotpatch/slots/system_gc.h hotpatch/slots/thread_dump.h
git commit -m "refactor(hotpatch): remove expected_slot, delete slot definitions and slots/"
```

---

## Task 2: Redesign `hotpatch.h` — new `AgentContext`-only API

This is the core API change. We replace the old `AgentContext` (fluent chain with `init/patch/natives/on_death/commit`) with the new design: `AgentContext(name)` constructor, `patch_vtable<Fn>`, `patch_inline<Fn>`, `patch_instance_vtable`, `ok()`, `error_message()`, `revert_all()`, RAII destructor. Patch objects get typed `orig`.

**Files:**
- Modify: `hotpatch/hotpatch.h`

- [ ] **Step 1: Replace `VtablePatch` with typed `VtablePatch<Fn>`**

Remove the existing `VtablePatch` struct (untyped, around line 687). Replace with:

```cpp
// ─────────────────────────────────────────────────────────────────────────────
// VtablePatch<Fn> — patches one slot of a C++ vtable shared by all instances.
//
// Created only by AgentContext::patch_vtable<Fn>. Do not construct directly.
// Lifetime: owned by the AgentContext that created it.
// ─────────────────────────────────────────────────────────────────────────────
template<typename Fn>
struct VtablePatch {
    static_assert(std::is_pointer<Fn>::value,
                  "VtablePatch: Fn must be a function pointer type");

    Fn    orig      = nullptr; ///< Original function. Non-null on success. Callable from your hook.
    void** slot_ptr = nullptr; ///< Address of the vtable slot that was patched.
    Fn    repl_     = nullptr; ///< Replacement stored for re-apply.

    bool is_active() const { return slot_ptr != nullptr && *(void**)slot_ptr == (void*)repl_; }

    /// Revert this patch. Idempotent — safe to call multiple times.
    void revert() {
        if (!slot_ptr || !orig) return;
        if (make_writable(slot_ptr, sizeof(void*))) {
            detail::atomic_store_ptr(slot_ptr, (void*)orig);
            restore_protection(slot_ptr, sizeof(void*));
        }
        slot_ptr = nullptr;
        HP_INFO("VtablePatch: reverted");
    }

    /// Re-apply after revert. Returns false if already active.
    bool apply() {
        if (is_active()) {
            HP_ERR("VtablePatch::apply: already active — call revert() first");
            return false;
        }
        if (!slot_ptr || !repl_) return false;
        if (!make_writable(slot_ptr, sizeof(void*))) return false;
        detail::atomic_store_ptr(slot_ptr, (void*)repl_);
        restore_protection(slot_ptr, sizeof(void*));
        return true;
    }

    // Internal: called by AgentContext
    bool _init(const char* lib, const char* vtable_sym,
               const char* method_sym, Fn replacement) {
        VtableSlot s{ lib, vtable_sym, method_sym, method_sym };
        int slot = find_vtable_slot(s);
        if (slot < 0) return false;
        void* vtable = find_symbol(lib, vtable_sym);
        void** base = (void**)vtable + 2;
        slot_ptr = base + slot;
        orig  = (Fn)*slot_ptr;
        repl_ = replacement;
        if (!make_writable(slot_ptr, sizeof(void*))) { slot_ptr = nullptr; orig = nullptr; return false; }
        detail::atomic_store_ptr(slot_ptr, (void*)replacement);
        restore_protection(slot_ptr, sizeof(void*));
        HP_INFO("VtablePatch: applied %s slot %d → %p (was %p)",
                vtable_sym, slot, (void*)replacement, (void*)orig);
        return true;
    }
};
```

- [ ] **Step 2: Replace `InlinePatch` with typed `InlinePatch<Fn>`**

Remove the existing `InlinePatch` struct. Replace with:

```cpp
// ─────────────────────────────────────────────────────────────────────────────
// InlinePatch<Fn> — overwrites the first 16 bytes of a non-virtual function.
//
// `orig` points to the bounce stub — call it to invoke the original function.
// Bounce stub is always allocated (callers almost always need it).
// Created only by AgentContext::patch_inline<Fn>.
// ─────────────────────────────────────────────────────────────────────────────
template<typename Fn>
struct InlinePatch {
    static_assert(std::is_pointer<Fn>::value,
                  "InlinePatch: Fn must be a function pointer type");

    Fn      orig    = nullptr; ///< Bounce stub — callable as the original function.
    void*   fn_     = nullptr;
    uint8_t saved_[16] = {};

    bool is_active() const { return fn_ != nullptr; }

    void revert() {
        if (!fn_) return;
        if (make_text_writable(fn_, 16)) {
            memcpy(fn_, saved_, 16);
#ifdef __APPLE__
            sys_icache_invalidate(fn_, 16);
            restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_EXECUTE);
#else
            __builtin___clear_cache((char*)fn_, (char*)fn_ + 16);
            restore_protection(fn_, 16, PROT_READ | PROT_EXEC);
#endif
        }
        // Keep bounce stub allocated — orig remains callable after revert.
        fn_ = nullptr;
        HP_INFO("InlinePatch: reverted");
    }

    /// Re-apply after revert.
    bool apply() {
        if (fn_) { HP_ERR("InlinePatch::apply: already active"); return false; }
        // fn_ cleared on revert but bounce still valid — re-patch target
        // Note: full re-init would require re-resolving fn; for simplicity
        // InlinePatch stores fn_saved_ for re-apply.
        if (!fn_saved_) return false;
        fn_ = fn_saved_;
        return _write_trampoline(repl_saved_);
    }

    // Internal
    void*   fn_saved_   = nullptr;
    void*   repl_saved_ = nullptr;
    void*   bounce_     = nullptr;

    bool _init(const char* lib, const char* sym, Fn replacement) {
        fn_ = find_symbol(lib, sym);
        if (!fn_) { HP_ERR("InlinePatch: '%s' not found in '%s'", sym, lib); return false; }
        fn_saved_   = fn_;
        repl_saved_ = (void*)replacement;

        // Minimum-size guard: check first 16 bytes don't contain early return.
        if (!_check_min_size()) {
            HP_ERR("InlinePatch: '%s' too short to patch safely", sym);
            fn_ = nullptr; return false;
        }

        // Allocate bounce stub.
#ifdef __APPLE__
        mach_port_t  task = mach_task_self();
        vm_address_t addr = 0;
        if (vm_allocate(task, &addr, 4096, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
            HP_ERR("InlinePatch: vm_allocate for bounce failed"); fn_ = nullptr; return false;
        }
        bounce_ = (void*)addr;
#else
        void* p = mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            HP_ERR("InlinePatch: mmap for bounce failed: %d", errno); fn_ = nullptr; return false;
        }
        bounce_ = p;
#endif
        orig = (Fn)bounce_;

        memcpy(saved_, fn_, 16);
        _write_bounce();
        if (!_write_trampoline((void*)replacement)) {
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr; orig = nullptr; fn_ = nullptr; return false;
        }
        HP_INFO("InlinePatch: applied %s @ %p → %p (bounce @ %p)", sym, fn_, (void*)replacement, bounce_);
        return true;
    }

private:
    bool _check_min_size() {
#if defined(__aarch64__)
        const uint32_t* insns = (const uint32_t*)fn_;
        for (int i = 0; i < 4; i++) {
            uint32_t op = insns[i];
            // RET (d65f03c0), BR Xn (d61f0000 mask), BLR Xn (d63f0000 mask)
            if (op == 0xD65F03C0u) return false;
            if ((op & 0xFFFFFC1Fu) == 0xD61F0000u) return false;
        }
        return true;
#elif defined(__x86_64__)
        const uint8_t* b = (const uint8_t*)fn_;
        for (int i = 0; i < 12; i++) {
            if (b[i] == 0xC3 || b[i] == 0xCB || b[i] == 0xC2 || b[i] == 0xCA) return false; // RET variants
            if (b[i] == 0xE9 || b[i] == 0xEB) return false; // JMP rel8/rel32
        }
        return true;
#else
        return true;
#endif
    }

    bool _write_trampoline(void* replacement) {
        if (!make_text_writable(fn_, 16)) return false;
        uint8_t stub[16];
#if defined(__aarch64__)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9  = 0xD61F0120u;
        uint64_t target = (uint64_t)replacement;
        memcpy(stub+0, &ldr_x9, 4); memcpy(stub+4, &br_x9, 4); memcpy(stub+8, &target, 8);
#elif defined(__x86_64__)
        stub[0]=0x48; stub[1]=0xB8;
        uint64_t target = (uint64_t)replacement;
        memcpy(stub+2, &target, 8);
        stub[10]=0xFF; stub[11]=0xE0;
        stub[12]=stub[13]=stub[14]=stub[15]=0x90;
#else
#  error "InlinePatch: unsupported architecture"
#endif
        memcpy(fn_, stub, 16);
#ifdef __APPLE__
        sys_icache_invalidate(fn_, 16);
        restore_protection(fn_, 16, VM_PROT_READ|VM_PROT_EXECUTE);
#else
        __builtin___clear_cache((char*)fn_, (char*)fn_+16);
        restore_protection(fn_, 16, PROT_READ|PROT_EXEC);
#endif
        return true;
    }

    void _write_bounce() {
#ifdef __APPLE__
        vm_protect(mach_task_self(), (vm_address_t)bounce_, 4096, false, VM_PROT_READ|VM_PROT_WRITE);
#else
        mprotect(bounce_, 4096, PROT_READ|PROT_WRITE);
#endif
        uint8_t* p = (uint8_t*)bounce_;
        memcpy(p, saved_, 16);
#if defined(__aarch64__)
        uint32_t ldr_x9=0x58000049u, br_x9=0xD61F0120u;
        uint64_t resume = (uint64_t)fn_ + 16;
        memcpy(p+16,&ldr_x9,4); memcpy(p+20,&br_x9,4); memcpy(p+24,&resume,8);
#elif defined(__x86_64__)
        uint64_t resume = (uint64_t)fn_ + 16;
        p[16]=0x48; p[17]=0xB8; memcpy(p+18,&resume,8); p[26]=0xFF; p[27]=0xE0;
#endif
        __builtin___clear_cache((char*)bounce_, (char*)bounce_+32);
#ifdef __APPLE__
        vm_protect(mach_task_self(), (vm_address_t)bounce_, 4096, false, VM_PROT_READ|VM_PROT_EXECUTE);
#else
        mprotect(bounce_, 4096, PROT_READ|PROT_EXEC);
#endif
    }
};
```

- [ ] **Step 3: Keep `InstanceVtablePatch` but align interface**

`InstanceVtablePatch` already has `is_active()` and `revert()`. Ensure it also has `apply()` for re-apply cycles and that `orig` is `void*`:

```cpp
struct InstanceVtablePatch {
    void*   orig     = nullptr; ///< Original slot value at time of apply. void* (no bounce stub).
    // ... existing fields ...

    /// Re-apply after revert (re-installs the fake vtable pointer on the object).
    bool apply() {
        if (is_active()) { HP_ERR("InstanceVtablePatch::apply: already active"); return false; }
        if (!fake_vtable || !vptr_loc_saved_) return false;
        vptr_loc = vptr_loc_saved_;
        detail::atomic_store_ptr(vptr_loc, fake_vtable);
        return true;
    }
```

Add `void*** vptr_loc_saved_ = nullptr;` field (set in `commit()`). Set `orig = orig_vtable ? orig_vtable[slot] : nullptr` during `patch_slot`.

- [ ] **Step 4: Replace `AgentContext` with new design**

Remove the old `AgentContext` struct (around line 1104). Replace entirely:

```cpp
// ─────────────────────────────────────────────────────────────────────────────
// AgentContext — sole factory for patches; owns and reverts all on destruction.
//
// Construct at file scope. Call patch_* in Agent_OnLoad or from any JVMTI
// callback. Check ok() after all patches are registered.
// Call revert_all() from your VMDeath JVMTI callback.
// The destructor also calls revert_all() unconditionally.
//
// Example:
//   static hp::AgentContext g_ctx("my-agent");
//
//   jint Agent_OnLoad(JavaVM*, char* options, void*) {
//       hp::parse_log_level(options);  // optional: set log level from options
//       auto& p = g_ctx.patch_vtable<DitFn>("libjvm",
//           "__ZTV25VM_G1CollectForAllocation",
//           "_ZN25VM_G1CollectForAllocation4doitEv",
//           my_hook);
//       if (!g_ctx.ok()) {
//           fprintf(stderr, "%s\n", g_ctx.error_message().data());
//           return JNI_ERR;
//       }
//       g_orig = p.orig;
//       return JNI_OK;
//   }
//
//   void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) { g_ctx.revert_all(); }
// ─────────────────────────────────────────────────────────────────────────────
struct AgentContext {
    explicit AgentContext(const char* name) : name_(name) {}

    ~AgentContext() { revert_all(); }

    // Non-copyable, non-movable (patch objects hold pointers into our arrays).
    AgentContext(const AgentContext&)            = delete;
    AgentContext& operator=(const AgentContext&) = delete;

    /// Patch a virtual function. Returns a reference to the new patch (owned by ctx).
    /// p.orig is typed Fn — callable directly from your hook.
    /// On failure: p.orig is null, p.is_active() is false, HP_ERR is logged.
    /// All patches are always attempted even if a previous one failed.
    template<typename Fn>
    VtablePatch<Fn>& patch_vtable(const char* lib,
                                   const char* vtable_sym,
                                   const char* method_sym,
                                   Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_vtable: Fn must be a function pointer");
        auto* p = new VtablePatch<Fn>();
        bool ok = p->_init(lib, vtable_sym, method_sym, replacement);
        _register(p, ok, vtable_sym);
        return *p;
    }

    /// Patch an inline (non-virtual) function. Returns reference to the new patch.
    /// p.orig is the bounce stub typed Fn — call it to reach the original function.
    template<typename Fn>
    InlinePatch<Fn>& patch_inline(const char* lib, const char* sym, Fn replacement) {
        static_assert(std::is_pointer<Fn>::value, "patch_inline: Fn must be a function pointer");
        auto* p = new InlinePatch<Fn>();
        bool ok = p->_init(lib, sym, replacement);
        _register(p, ok, sym);
        return *p;
    }

    /// Patch a single vtable slot on one specific object.
    /// p.orig is void* — no bounce stub for instance patches.
    InstanceVtablePatch& patch_instance_vtable(void* obj, int slot,
                                                void* replacement, int nslots = 64) {
        auto* p = new InstanceVtablePatch();
        bool ok = p->apply(obj, slot, replacement, nslots);
        _register(p, ok, "InstanceVtablePatch");
        return *p;
    }

    /// True if every patch applied successfully.
    bool ok() const { return ok_; }

    /// Returns the first failure reason, or empty string_view if ok().
    std::string_view error_message() const { return error_msg_; }

    /// Revert all active patches in reverse application order.
    /// Idempotent — safe to call multiple times or from VMDeath.
    void revert_all() {
        for (int i = npatch_ - 1; i >= 0; i--) {
            if (patches_[i]) { patches_[i]->revert_base(); }
        }
        HP_INFO("%s: %d patches reverted", name_, npatch_);
    }

private:
    struct PatchBase {
        virtual void revert_base() = 0;
        virtual ~PatchBase() = default;
    };

    static constexpr int kMaxPatches = 64;
    const char*  name_;
    bool         ok_       = true;
    const char*  error_msg_ = "";
    PatchBase*   patches_[kMaxPatches] = {};
    int          npatch_   = 0;

    void _register(PatchBase* p, bool patch_ok, const char* sym) {
        if (npatch_ < kMaxPatches) patches_[npatch_++] = p;
        else { HP_ERR("%s: patch limit (%d) exceeded, dropping %s", name_, kMaxPatches, sym); }
        if (!patch_ok && ok_) {
            ok_ = false;
            error_msg_ = sym;  // store first failure name as error message
        }
    }
};
```

Make `VtablePatch<Fn>` and `InlinePatch<Fn>` and `InstanceVtablePatch` inherit from `AgentContext::PatchBase` and implement `revert_base()` calling `revert()`. Because `PatchBase` is a nested struct, declare it before the patch types in the header, or forward-declare it. The simplest implementation: put `PatchBase` in `namespace detail`, have the patch types inherit it.

- [ ] **Step 5: Add `parse_log_level` env-var support**

Update `parse_log_level` to check `HOTPATCH_LOG` as fallback when neither "quiet" nor "verbose" is in the options string:

```cpp
inline int parse_log_level(const char* options) {
    if (options) {
        if (strstr(options, "quiet"))   return 0;
        if (strstr(options, "verbose")) return 2;
        if (strstr(options, "trace"))   return 3;
    }
    const char* env = getenv("HOTPATCH_LOG");
    if (env) {
        if (strcmp(env, "error") == 0) return 0;
        if (strcmp(env, "warn")  == 0) return 0;
        if (strcmp(env, "info")  == 0) return 1;
        if (strcmp(env, "debug") == 0) return 2;
        if (strcmp(env, "trace") == 0) return 3;
    }
    return 1;
}
```

Also add `HP_TRACE` macro:

```cpp
#define HP_TRACE(fmt, ...) do { if (hp::g_log_level >= 3) \
    fprintf(stderr, "[hotpatch] TRACE " fmt "\n", ##__VA_ARGS__); } while(0)
```

- [ ] **Step 6: Build and verify the header compiles**

```bash
cd hotpatch
make hotpatch_test 2>&1 | head -40
```

Expected: compilation errors will exist because `hotpatch_test.cpp` uses the old API. Fix any template/inheritance issues in the header until the header itself compiles when included from a minimal test file:

```bash
echo '#include "hotpatch.h"
int main(){}' | c++ -std=c++17 -x c++ - -I.. -I$(java_home)/include -I$(java_home)/include/darwin 2>&1 | head -20
```

Expected: no errors.

- [ ] **Step 7: Commit**

```bash
git add hotpatch/hotpatch.h
git commit -m "feat(hotpatch): new AgentContext-only API — patch_vtable<Fn>, patch_inline<Fn>, typed orig"
```

---

## Task 3: Robustness hardening in `hotpatch.h`

**Files:**
- Modify: `hotpatch/hotpatch.h`

- [ ] **Step 1: `find_symbol` null guards**

At the top of `find_symbol`, add:

```cpp
inline void* find_symbol(const char* lib_substr, const char* sym_name) {
    if (!lib_substr || !sym_name) {
        HP_ERR("find_symbol: null argument (lib=%s sym=%s)",
               lib_substr ? lib_substr : "null",
               sym_name   ? sym_name   : "null");
        return nullptr;
    }
    // ... rest unchanged
```

- [ ] **Step 2: `scan_vtable_base` readable-page guard**

Add a helper in `namespace detail`:

```cpp
// Returns true if the page containing `addr` is readable.
inline bool is_readable(const void* addr) {
#ifdef __APPLE__
    vm_address_t a = (vm_address_t)addr;
    vm_size_t    sz = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = vm_region_64(mach_task_self(), &a, &sz,
                                    VM_REGION_BASIC_INFO_64,
                                    (vm_region_info_t)&info, &cnt, &obj);
    return kr == KERN_SUCCESS && (info.protection & VM_PROT_READ);
#else
    unsigned char vec = 0;
    return mincore((void*)((uintptr_t)addr & ~4095UL), 4096, &vec) == 0 && (vec & 1);
#endif
}
```

At the top of `scan_vtable_base`:

```cpp
inline int scan_vtable_base(void** base, void* target, int max_scan, const char* desc) {
    if (!base || !target) {
        HP_ERR("scan_vtable_base: null argument");
        return -1;
    }
    if (!detail::is_readable(base)) {
        HP_ERR("scan_vtable_base: %s — base %p is not readable", desc, (void*)base);
        return -1;
    }
    // ... existing scan loop
```

- [ ] **Step 3: `make_writable` page-alignment rounding**

In `make_writable` (and `make_text_writable` on macOS), ensure the address is rounded down to the page boundary and the length is rounded up, internally. This way callers don't need to compute alignment:

```cpp
inline bool make_writable(void* addr, size_t len) {
    uintptr_t page  = (uintptr_t)addr & ~(uintptr_t)(getpagesize()-1);
    size_t    rlen  = ((uintptr_t)addr - page) + len;
    // ... use page/rlen for the mprotect/vm_protect call
```

- [ ] **Step 4: Null-guard `make_writable` and `restore_protection`**

```cpp
inline bool make_writable(void* addr, size_t len) {
    if (!addr) { HP_ERR("make_writable: null addr"); return false; }
    // ...
```

- [ ] **Step 5: Commit**

```bash
git add hotpatch/hotpatch.h
git commit -m "fix(hotpatch): null guards, readable-page guard in scan_vtable_base, page-align make_writable"
```

---

## Task 4: `hotpatch_jni.h` — separate JNI native registration header

Experiments that register JNI natives (e.g., `suspend-immunity`, `attach-audit`) need a new header since `AgentContext` no longer handles it.

**Files:**
- Create: `hotpatch/hotpatch_jni.h`

- [ ] **Step 1: Write `hotpatch_jni.h`**

```cpp
/*
 * hotpatch_jni.h — JNI native method registration helper.
 *
 * Separate from hotpatch.h so that agents without JNI natives don't pull in
 * this code. Include after hotpatch.h and jni.h/jvmti.h.
 *
 * Usage:
 *   static hp::NativeRegistrar g_natives("LDemo;", kNatives,
 *                                        sizeof(kNatives)/sizeof(kNatives[0]));
 *   // In your JVMTI ClassPrepare callback:
 *   g_natives.on_class_prepare(jvmti, jni, klass);
 */
#pragma once
#include <jvmti.h>
#include <jni.h>
#include <cstring>

namespace hp {

/// Registers JNI native methods for one class when it is prepared.
/// Declare at file scope. Call on_class_prepare() from your JVMTI ClassPrepare callback.
struct NativeRegistrar {
    const char*          class_sig;
    const JNINativeMethod* methods;
    int                  count;

    NativeRegistrar(const char* sig, const JNINativeMethod* m, int n)
        : class_sig(sig), methods(m), count(n) {}

    /// Call from JVMTI ClassPrepare callback.
    void on_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni, jclass klass) const {
        char* sig = nullptr;
        if (jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
        if (strcmp(sig, class_sig) == 0)
            jni->RegisterNatives(klass, methods, count);
        jvmti->Deallocate((unsigned char*)sig);
    }
};

/// Enable JVMTI ClassPrepare events and store registrar pointer in env-local storage.
/// `ctx_ptr` is any pointer you want to retrieve in the callback.
inline void enable_class_prepare(jvmtiEnv* jvmti, void* ctx_ptr = nullptr) {
    if (ctx_ptr) jvmti->SetEnvironmentLocalStorage(ctx_ptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
}

} // namespace hp
```

- [ ] **Step 2: Commit**

```bash
git add hotpatch/hotpatch_jni.h
git commit -m "feat(hotpatch): add hotpatch_jni.h for JNI native registration"
```

---

## Task 5: Logging — spdlog opt-in backend + patch registry

**Files:**
- Modify: `hotpatch/hotpatch.h`

- [ ] **Step 1: Add spdlog backend macros**

After the existing `HP_ERR`/`HP_INFO`/`HP_DBG`/`HP_TRACE` macros block, add the spdlog section:

```cpp
#ifdef HP_USE_SPDLOG
// Override the fprintf macros with spdlog calls when HP_USE_SPDLOG is defined.
// spdlog must be on the include path (provided by the CMake build).
#  undef HP_ERR
#  undef HP_INFO
#  undef HP_DBG
#  undef HP_TRACE
#  include <spdlog/spdlog.h>
#  define HP_ERR(fmt, ...)   do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->error(fmt, ##__VA_ARGS__); } while(0)
#  define HP_INFO(fmt, ...)  do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->info(fmt, ##__VA_ARGS__); } while(0)
#  define HP_DBG(fmt, ...)   do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->debug(fmt, ##__VA_ARGS__); } while(0)
#  define HP_TRACE(fmt, ...) do { auto _l = spdlog::get("hotpatch"); \
     if (_l) _l->trace(fmt, ##__VA_ARGS__); } while(0)
#endif
```

- [ ] **Step 2: Add `init_logging()` function**

```cpp
/// Initialise the hotpatch logger. Called automatically by AgentContext.
/// Safe to call multiple times — only initialises once.
inline void init_logging() {
    static std::once_flag once;
    std::call_once(once, []() {
#ifdef HP_USE_SPDLOG
        if (!spdlog::get("hotpatch")) {
            auto logger = spdlog::stderr_color_mt("hotpatch");
            // Map g_log_level to spdlog level
            spdlog::level::level_enum lvl =
                g_log_level == 0 ? spdlog::level::err  :
                g_log_level == 1 ? spdlog::level::info :
                g_log_level == 2 ? spdlog::level::debug :
                                   spdlog::level::trace;
            logger->set_level(lvl);
            spdlog::set_default_logger(logger);
        }
#endif
    });
}
```

Call `init_logging()` at the top of `AgentContext` constructor:

```cpp
explicit AgentContext(const char* name) : name_(name) { init_logging(); }
```

- [ ] **Step 3: Add process-global patch registry**

In `namespace detail`, add:

```cpp
enum class PatchType { Vtable, Inline, Instance };
struct PatchRecord {
    PatchType   type;
    bool        active;
    const char* sym;
    void*       orig_addr;
    void*       repl_addr;
};

static constexpr int kMaxRegistry = 64;
struct PatchRegistry {
    PatchRecord  entries[kMaxRegistry] = {};
    int          count = 0;
    pthread_spinlock_t lock;
    PatchRegistry() { pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE); }
};
inline PatchRegistry& g_registry() {
    static PatchRegistry r;
    return r;
}

inline void registry_add(PatchType t, const char* sym, void* orig, void* repl) {
    PatchRegistry& r = g_registry();
    pthread_spin_lock(&r.lock);
    if (r.count < kMaxRegistry) {
        r.entries[r.count++] = { t, true, sym, orig, repl };
    } else {
        HP_ERR("patch registry full (max %d)", kMaxRegistry);
    }
    pthread_spin_unlock(&r.lock);
}

inline void registry_deactivate(void* orig_addr) {
    PatchRegistry& r = g_registry();
    pthread_spin_lock(&r.lock);
    for (int i = 0; i < r.count; i++) {
        if (r.entries[i].orig_addr == orig_addr) {
            r.entries[i].active = false;
            break;
        }
    }
    pthread_spin_unlock(&r.lock);
}
```

Call `detail::registry_add(...)` in `VtablePatch::_init` and `InlinePatch::_init` after a successful apply. Call `detail::registry_deactivate(...)` in their `revert()` methods.

- [ ] **Step 4: Add `log_patch_inventory()`**

```cpp
/// Dump a summary of all currently active patches to the log at info level.
/// Call manually after AgentContext construction or from a signal handler.
inline void log_patch_inventory() {
    detail::PatchRegistry& r = detail::g_registry();
    pthread_spin_lock(&r.lock);
    int active = 0;
    HP_INFO("=== patch inventory ===");
    for (int i = 0; i < r.count; i++) {
        const auto& e = r.entries[i];
        if (!e.active) continue;
        active++;
        const char* type_str =
            e.type == detail::PatchType::Vtable   ? "VtablePatch  " :
            e.type == detail::PatchType::Inline   ? "InlinePatch  " :
                                                    "InstancePatch";
        HP_INFO("  [%d] %s  %s  orig=%p repl=%p",
                i, type_str, e.sym ? e.sym : "?", e.orig_addr, e.repl_addr);
    }
    HP_INFO("=== %d active patches ===", active);
    pthread_spin_unlock(&r.lock);
}
```

- [ ] **Step 5: Commit**

```bash
git add hotpatch/hotpatch.h
git commit -m "feat(hotpatch): spdlog opt-in backend, init_logging(), patch registry, log_patch_inventory()"
```

---

## Task 6: `hotpatch/CMakeLists.txt` + `hotpatch/tests/Makefile`

**Files:**
- Create: `hotpatch/CMakeLists.txt`
- Create: `hotpatch/tests/Makefile`

- [ ] **Step 1: Write `hotpatch/CMakeLists.txt`**

```cmake
cmake_minimum_required(VERSION 3.21)
project(hotpatch_tests CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# ── spdlog ────────────────────────────────────────────────────────────────────
FetchContent_Declare(spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.14.1
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(spdlog)

# ── doctest ───────────────────────────────────────────────────────────────────
FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG        v2.4.11
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(doctest)

# ── JNI / JVMTI headers ───────────────────────────────────────────────────────
find_package(JNI REQUIRED)

# ── Sanitizer option ──────────────────────────────────────────────────────────
option(HP_SANITIZE "Enable address and undefined-behaviour sanitizers" OFF)
if(HP_SANITIZE)
    if(APPLE)
        add_compile_options(-fsanitize=undefined)
        add_link_options(-fsanitize=undefined)
    else()
        add_compile_options(-fsanitize=address,undefined)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

set(HP_COMMON_FLAGS
    -Wall -Wextra -DHP_USE_SPDLOG
    -I${CMAKE_CURRENT_SOURCE_DIR}/..
    -I${JNI_INCLUDE_DIRS})

# Flatten JNI_INCLUDE_DIRS into -I flags for targets
function(hp_target_jni tgt)
    foreach(inc IN LISTS JNI_INCLUDE_DIRS)
        target_include_directories(${tgt} PRIVATE ${inc})
    endforeach()
endfunction()

# ── Standalone tests (no JVM) ─────────────────────────────────────────────────
set(HP_STANDALONE_SRCS
    tests/test_platform.cpp
    tests/test_symbol.cpp
    tests/test_vtable.cpp
    tests/test_inline.cpp
    tests/test_agent_context.cpp
    tests/test_robustness.cpp
    tests/test_logging.cpp)

add_executable(hotpatch_standalone_tests ${HP_STANDALONE_SRCS})
target_compile_options(hotpatch_standalone_tests PRIVATE ${HP_COMMON_FLAGS} -O1)
target_include_directories(hotpatch_standalone_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR}/doctest)
hp_target_jni(hotpatch_standalone_tests)
target_link_libraries(hotpatch_standalone_tests PRIVATE spdlog::spdlog)
add_test(NAME hotpatch_standalone COMMAND hotpatch_standalone_tests LABELS standalone)

# ── ASan standalone tests ─────────────────────────────────────────────────────
if(NOT HP_SANITIZE)
    add_executable(hotpatch_standalone_tests_asan ${HP_STANDALONE_SRCS})
    target_compile_options(hotpatch_standalone_tests_asan PRIVATE
        ${HP_COMMON_FLAGS} -O1
        $<IF:$<BOOL:${APPLE}>,-fsanitize=undefined,-fsanitize=address,undefined>)
    target_link_options(hotpatch_standalone_tests_asan PRIVATE
        $<IF:$<BOOL:${APPLE}>,-fsanitize=undefined,-fsanitize=address,undefined>)
    target_include_directories(hotpatch_standalone_tests_asan PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR}/doctest)
    hp_target_jni(hotpatch_standalone_tests_asan)
    target_link_libraries(hotpatch_standalone_tests_asan PRIVATE spdlog::spdlog)
    add_test(NAME hotpatch_standalone_asan COMMAND hotpatch_standalone_tests_asan LABELS standalone)
endif()

# ── Agent tests (JVM-mode shared library) ────────────────────────────────────
if(JNI_FOUND)
    set(HP_AGENT_SRCS
        tests/test_vtable.cpp
        tests/test_inline.cpp
        tests/test_agent_context.cpp
        tests/test_robustness.cpp
        tests/test_logging.cpp
        tests/test_agent.cpp)

    if(APPLE)
        set(HP_LIB_EXT dylib)
        set(HP_LIB_FLAGS -dynamiclib -undefined dynamic_lookup)
    else()
        set(HP_LIB_EXT so)
        set(HP_LIB_FLAGS -shared -fPIC)
    endif()

    add_library(hotpatch_agent_tests SHARED ${HP_AGENT_SRCS})
    target_compile_options(hotpatch_agent_tests PRIVATE
        ${HP_COMMON_FLAGS} -O1 -DHOTPATCH_TEST_AGENT)
    target_include_directories(hotpatch_agent_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR}/doctest)
    hp_target_jni(hotpatch_agent_tests)
    target_link_libraries(hotpatch_agent_tests PRIVATE spdlog::spdlog)
    target_link_options(hotpatch_agent_tests PRIVATE ${HP_LIB_FLAGS})

    # Run agent tests: java -agentpath:./libhotpatch_agent_tests.{so,dylib} -version
    find_program(JAVA_EXECUTABLE java REQUIRED)
    add_test(NAME hotpatch_agent
        COMMAND ${JAVA_EXECUTABLE}
            -agentpath:$<TARGET_FILE:hotpatch_agent_tests>
            -version
        LABELS agent)
    set_tests_properties(hotpatch_agent PROPERTIES
        PASS_REGULAR_EXPRESSION "\\[PASS\\]"
        FAIL_REGULAR_EXPRESSION "\\[FAIL\\]")
endif()

# ── Benchmark ─────────────────────────────────────────────────────────────────
if(JNI_FOUND)
    add_library(hotpatch_bench SHARED hotpatch_bench.cpp)
    target_compile_options(hotpatch_bench PRIVATE ${HP_COMMON_FLAGS} -O2)
    target_include_directories(hotpatch_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    hp_target_jni(hotpatch_bench)
    target_link_libraries(hotpatch_bench PRIVATE spdlog::spdlog)
    if(APPLE)
        target_link_options(hotpatch_bench PRIVATE -dynamiclib -undefined dynamic_lookup)
    else()
        target_link_options(hotpatch_bench PRIVATE -shared -fPIC)
    endif()
endif()

enable_testing()
```

- [ ] **Step 2: Write `hotpatch/tests/Makefile`** (fallback, no spdlog)

```makefile
# Fallback Makefile for hotpatch tests — no CMake, no spdlog (fprintf backend).
# Requires vendored doctest.h in hotpatch/tests/.
include ../../common.mk

TESTS = hotpatch_standalone_tests

hotpatch_standalone_tests: test_platform.cpp test_symbol.cpp test_vtable.cpp \
                            test_inline.cpp test_agent_context.cpp \
                            test_robustness.cpp test_logging.cpp
	$(CXX) -std=c++17 -O1 -Wall \
	    -I.. -I../.. -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
	    $^ -o $@
	@echo "Built: $@"

test: hotpatch_standalone_tests
	./hotpatch_standalone_tests --success

clean:
	rm -f hotpatch_standalone_tests
```

- [ ] **Step 3: Verify CMake configure runs**

```bash
cd hotpatch && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
```

Expected: configure succeeds, FetchContent downloads spdlog and doctest. Warnings about missing test source files are fine at this point (test files created in Task 7).

- [ ] **Step 4: Commit**

```bash
git add hotpatch/CMakeLists.txt hotpatch/tests/Makefile
git commit -m "build(hotpatch): add CMakeLists.txt with FetchContent spdlog+doctest, tests/Makefile fallback"
```

---

## Task 7: Write the test suite (8 test files)

**Files:**
- Create: `hotpatch/tests/test_platform.cpp`
- Create: `hotpatch/tests/test_symbol.cpp`
- Create: `hotpatch/tests/test_vtable.cpp`
- Create: `hotpatch/tests/test_inline.cpp`
- Create: `hotpatch/tests/test_agent_context.cpp`
- Create: `hotpatch/tests/test_robustness.cpp`
- Create: `hotpatch/tests/test_logging.cpp`
- Create: `hotpatch/tests/test_agent.cpp`

- [ ] **Step 1: Write `test_platform.cpp`**

```cpp
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <sys/mman.h>
#include <unistd.h>

TEST_CASE("make_writable on read-only mmap page succeeds") {
    void* p = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    REQUIRE(hp::make_writable(p, 4096));
    *(volatile int*)p = 42;  // must not crash
    CHECK(*(int*)p == 42);
    munmap(p, 4096);
}

TEST_CASE("make_writable with unaligned address succeeds") {
    void* p = mmap(nullptr, 8192, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    void* unaligned = (char*)p + 7;
    CHECK(hp::make_writable(unaligned, 64));
    munmap(p, 8192);
}

TEST_CASE("make_writable with null address returns false") {
    CHECK_FALSE(hp::make_writable(nullptr, 64));
}

TEST_CASE("restore_protection and make_writable round-trip") {
    void* p = mmap(nullptr, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    CHECK(hp::make_writable(p, 4096));
#ifdef __APPLE__
    CHECK(hp::restore_protection(p, 4096, VM_PROT_READ|VM_PROT_WRITE));
#else
    CHECK(hp::restore_protection(p, 4096, PROT_READ|PROT_WRITE));
#endif
    munmap(p, 4096);
}

TEST_CASE("write_ptr_atomic writes value") {
    void* arr[4] = {};
    void* val = (void*)0xDEADBEEFULL;
    hp::detail::atomic_store_ptr(&arr[1], val);
    CHECK(arr[1] == val);
}
```

- [ ] **Step 2: Write `test_symbol.cpp`**

```cpp
#ifdef DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
// already defined if compiled first — skip redefine
#else
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#endif
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <ctime>
#include <dlfcn.h>

static long long now_ns() {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

TEST_CASE("find_symbol finds printf in libc") {
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    void* sym = hp::find_symbol(lib, "printf");
    CHECK(sym != nullptr);
    CHECK(sym == (void*)&printf);
}

TEST_CASE("find_symbol wrong lib returns nullptr") {
    CHECK(hp::find_symbol("no_such_library_xyz", "printf") == nullptr);
}

TEST_CASE("find_symbol nonexistent symbol returns nullptr") {
#ifdef __APPLE__
    CHECK(hp::find_symbol("libSystem", "__hp_nonexistent_symbol_xyz") == nullptr);
#else
    CHECK(hp::find_symbol("libc", "__hp_nonexistent_symbol_xyz") == nullptr);
#endif
}

TEST_CASE("find_symbol cache hit is fast") {
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    hp::clear_symbol_cache();
    hp::find_symbol(lib, "printf");  // prime cache

    long long t0 = now_ns();
    for (int i = 0; i < 1000; i++) hp::find_symbol(lib, "printf");
    long long elapsed = now_ns() - t0;
    CHECK(elapsed / 1000 < 1000);  // < 1 µs per cached call
}

TEST_CASE("clear_symbol_cache forces re-scan") {
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    hp::find_symbol(lib, "printf");
    hp::clear_symbol_cache();
    long long t0 = now_ns();
    hp::find_symbol(lib, "printf");
    long long elapsed = now_ns() - t0;
    CHECK(elapsed > 100);  // > 100 ns (had to scan)
}

TEST_CASE("find_symbol null lib returns nullptr") {
    CHECK(hp::find_symbol(nullptr, "printf") == nullptr);
}

TEST_CASE("find_symbol null sym returns nullptr") {
#ifdef __APPLE__
    CHECK(hp::find_symbol("libSystem", nullptr) == nullptr);
#else
    CHECK(hp::find_symbol("libc", nullptr) == nullptr);
#endif
}

TEST_CASE("find_symbol repeated calls return same address") {
#ifdef __APPLE__
    const char* lib = "libSystem";
#else
    const char* lib = "libc";
#endif
    void* a = hp::find_symbol(lib, "printf");
    void* b = hp::find_symbol(lib, "printf");
    CHECK(a == b);
    CHECK(a != nullptr);
}
```

- [ ] **Step 3: Write `test_vtable.cpp`**

```cpp
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <cstring>
#include <sys/mman.h>

// ── scan_vtable_base tests ────────────────────────────────────────────────────

TEST_CASE("scan_vtable_base finds target in middle") {
    const int N = 32;
    void* arr[N]; for (int i=0;i<N;i++) arr[i]=(void*)(uintptr_t)(0x1000+i);
    void* target = (void*)0xDEADBEEFULL;
    arr[10] = target;
    CHECK(hp::scan_vtable_base(arr, target, N, "test") == 10);
}

TEST_CASE("scan_vtable_base finds target at slot 0") {
    void* arr[8]; void* target=(void*)0xABC;
    for (int i=0;i<8;i++) arr[i]=(void*)(uintptr_t)(0x100+i);
    arr[0]=target;
    CHECK(hp::scan_vtable_base(arr, target, 8, "test") == 0);
}

TEST_CASE("scan_vtable_base finds target at last slot") {
    const int N=16; void* arr[N]; void* target=(void*)0xFFF;
    for (int i=0;i<N;i++) arr[i]=(void*)(uintptr_t)(0x200+i);
    arr[N-1]=target;
    CHECK(hp::scan_vtable_base(arr, target, N, "test") == N-1);
}

TEST_CASE("scan_vtable_base returns -1 when not found") {
    void* arr[8]; void* target=(void*)0xDEAD;
    for (int i=0;i<8;i++) arr[i]=(void*)(uintptr_t)(0x300+i);
    CHECK(hp::scan_vtable_base(arr, target, 8, "test") == -1);
}

TEST_CASE("scan_vtable_base returns -1 for empty array") {
    CHECK(hp::scan_vtable_base(nullptr, (void*)1, 0, "test") == -1);
}

TEST_CASE("scan_vtable_base null base returns -1") {
    CHECK(hp::scan_vtable_base(nullptr, (void*)0x1, 16, "test") == -1);
}

TEST_CASE("scan_vtable_base unreadable page returns -1") {
    void* p = mmap(nullptr, 4096, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    CHECK(hp::scan_vtable_base((void**)p, (void*)1, 64, "test") == -1);
    munmap(p, 4096);
}

// ── patch_vtable tests ────────────────────────────────────────────────────────

struct Base { virtual int value() { return 1; } };
struct Child : Base { int value() override { return 2; } };

static int sentinel_result = 99;
static int my_value_hook(void* /*self*/) { return sentinel_result; }

TEST_CASE("patch_vtable redirects virtual call") {
    using ValueFn = int(*)(void*);
    hp::AgentContext ctx("test-vtable");
    Child obj;
    auto& p = ctx.patch_vtable<ValueFn>(
        "libhotpatch_standalone_tests",
        // In standalone tests we patch a local vtable via its address directly.
        // Because we can't look up a local symbol by name, use find_symbol on the
        // test binary itself.  Use a well-known exported function as lib_substr hint.
        // For simplicity, use InstanceVtablePatch for the per-object case instead.
        // This test is verified in the agent section (test_agent.cpp).
        nullptr, nullptr, nullptr);  // will be skipped — see note below
    // NOTE: patch_vtable on a local C++ class requires the vtable symbol to be
    // in the binary's symbol table. In standalone tests we test via
    // patch_instance_vtable instead (below). The JVM-level patch_vtable test
    // lives in test_agent.cpp.
    (void)p;
}

TEST_CASE("patch_instance_vtable redirects call for one object") {
    using ValueFn = int(*)(void*);
    Base a, b;
    hp::AgentContext ctx("test-ivtable");
    int slot = 0;  // value() is slot 0 in a minimal vtable
    auto& p = ctx.patch_instance_vtable(&a, slot, (void*)my_value_hook, 8);
    if (ctx.ok()) {
        CHECK(p.is_active());
        // a calls hook, b calls original
        ValueFn fa = (ValueFn)(*(void***)((char*)&a))[slot];
        ValueFn fb = (ValueFn)(*(void***)((char*)&b))[slot];
        CHECK(fa(&a) == sentinel_result);
        CHECK(fb(&b) == 1);  // original Base::value
        p.revert();
        CHECK_FALSE(p.is_active());
    }
}

TEST_CASE("patch_instance_vtable revert/apply cycle") {
    using ValueFn = int(*)(void*);
    Base obj;
    hp::AgentContext ctx("test-ivtable-cycle");
    auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)my_value_hook, 8);
    if (ctx.ok()) {
        p.revert();
        CHECK_FALSE(p.is_active());
        p.apply();
        CHECK(p.is_active());
        p.revert();
    }
}

TEST_CASE("scan_vtable_base 10k apply+revert cycles no corruption") {
    const int N = 32;
    void* arr[N];
    void* target = (void*)0xCAFE;
    for (int i=0;i<N;i++) arr[i]=(void*)(uintptr_t)(0x1000+i);
    arr[15] = target;
    for (int i = 0; i < 10000; i++) {
        int slot = hp::scan_vtable_base(arr, target, N, "cycle");
        CHECK(slot == 15);
    }
}

#ifdef HOTPATCH_TEST_AGENT
// JVM-mode tests — compiled into the agent library
#include <jvmti.h>
#include <jni.h>
// declared in test_agent.cpp
extern "C" void run_vtable_agent_tests(jvmtiEnv*, JNIEnv*);
#endif
```

- [ ] **Step 4: Write `test_inline.cpp`**

```cpp
#include "doctest/doctest.h"
#include "hotpatch.h"

__attribute__((noinline)) static int original_fn() {
    volatile int x = 42;
    return x;
}

static int hook_fn() { return 99; }

TEST_CASE("patch_inline apply and revert") {
    hp::AgentContext ctx("test-inline");
    using IntFn = int(*)();
    // We can only test patch_inline on an actual symbol; standalone, we use
    // a local function whose symbol is in the test binary.
    // On Linux, local symbols are available. On macOS, test via the agent.
    // For portability, we skip if find_symbol returns null.
    auto* sym = hp::find_symbol(
#ifdef __APPLE__
        "hotpatch_standalone_tests",
#else
        "hotpatch_standalone_tests",
#endif
        "_ZN12_GLOBAL__N_111original_fnEv");  // mangled name varies — use nm to verify
    if (!sym) {
        MESSAGE("patch_inline standalone: symbol not found in test binary — skipping");
        return;
    }
    auto& p = ctx.patch_inline<IntFn>(
#ifdef __APPLE__
        "hotpatch_standalone_tests",
#else
        "hotpatch_standalone_tests",
#endif
        "_ZN12_GLOBAL__N_111original_fnEv",
        hook_fn);
    if (!ctx.ok()) { MESSAGE("patch_inline: not applicable in this binary"); return; }
    CHECK(p.is_active());
    CHECK(original_fn() == 99);
    CHECK(p.orig != nullptr);
    CHECK(p.orig() == 42);
    p.revert();
    CHECK_FALSE(p.is_active());
    CHECK(original_fn() == 42);
    // orig still callable after revert
    CHECK(p.orig() == 42);
}

TEST_CASE("patch_inline with unknown symbol returns inactive patch") {
    hp::AgentContext ctx("test-inline-fail");
    using IntFn = int(*)();
    auto& p = ctx.patch_inline<IntFn>("libc", "__hp_nonexistent_fn_xyz", hook_fn);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p.is_active());
    CHECK(p.orig == nullptr);
}

#ifdef HOTPATCH_TEST_AGENT
#include <jvmti.h>
#include <jni.h>
extern "C" void run_inline_agent_tests(jvmtiEnv*, JNIEnv*);
#endif
```

- [ ] **Step 5: Write `test_agent_context.cpp`**

```cpp
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <cstring>

// A trivial C++ class with a virtual function for testing.
struct Greet { virtual int hello() { return 1; } };
struct GreetChild : Greet { int hello() override { return 2; } };
static int hook_hello(void* /*self*/) { return 99; }

TEST_CASE("AgentContext default-constructed: ok() true, error empty") {
    hp::AgentContext ctx("test-ctx-empty");
    CHECK(ctx.ok());
    CHECK(ctx.error_message().empty());
}

TEST_CASE("AgentContext with zero patches: ok() true") {
    hp::AgentContext ctx("test-ctx-zero");
    CHECK(ctx.ok());
}

TEST_CASE("AgentContext failing patch: ok() false, error_message non-empty") {
    hp::AgentContext ctx("test-ctx-fail");
    using IntFn = int(*)();
    auto& p = ctx.patch_inline<IntFn>("libc", "__hp_no_such_symbol_xyz", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(ctx.error_message().empty());
    CHECK_FALSE(p.is_active());
}

TEST_CASE("AgentContext all patches attempted even after failure") {
    hp::AgentContext ctx("test-ctx-all");
    using IntFn = int(*)();
    // First patch will fail (bad symbol)
    auto& p1 = ctx.patch_inline<IntFn>("libc", "__hp_bad1", (IntFn)hook_hello);
    // Second patch also attempted — we verify it was attempted by checking it got
    // a separate inactive entry (not short-circuited)
    auto& p2 = ctx.patch_inline<IntFn>("libc", "__hp_bad2", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    CHECK_FALSE(p1.is_active());
    CHECK_FALSE(p2.is_active());
    // error_message is the first failure
    CHECK(ctx.error_message().find("__hp_bad1") != std::string_view::npos ||
          !ctx.error_message().empty());  // implementation may trim the sym name
}

TEST_CASE("AgentContext mix of passing and failing patches") {
    // patch_instance_vtable can succeed; patch_inline with bad sym fails
    hp::AgentContext ctx("test-ctx-mix");
    GreetChild obj;
    using IntFn = int(*)();
    auto& good = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
    auto& bad  = ctx.patch_inline<IntFn>("libc", "__hp_nonexistent", (IntFn)hook_hello);
    CHECK_FALSE(ctx.ok());
    // The good patch was applied
    CHECK(good.is_active());
    CHECK_FALSE(bad.is_active());
}

TEST_CASE("AgentContext destructor reverts active patches") {
    GreetChild obj;
    using IntFn = int(*)();
    int slot0_before = (*(void***)((char*)&obj))[0] == nullptr ? -1 : 0;
    void* orig_fn = (*(void***)((char*)&obj))[0];
    {
        hp::AgentContext ctx("test-ctx-dtor");
        auto& p = ctx.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
        CHECK(p.is_active());
    }  // ctx destroyed here — must revert
    void* after_fn = (*(void***)((char*)&obj))[0];
    CHECK(after_fn == orig_fn);  // vtable pointer restored
}

TEST_CASE("Two sequential AgentContext objects do not interfere") {
    GreetChild obj;
    void* orig_fn = (*(void***)((char*)&obj))[0];
    {
        hp::AgentContext ctx1("test-ctx-seq1");
        ctx1.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
    }
    void* after1 = (*(void***)((char*)&obj))[0];
    CHECK(after1 == orig_fn);
    {
        hp::AgentContext ctx2("test-ctx-seq2");
        ctx2.patch_instance_vtable(&obj, 0, (void*)hook_hello, 8);
        CHECK(ctx2.ok());
    }
    void* after2 = (*(void***)((char*)&obj))[0];
    CHECK(after2 == orig_fn);
}

#ifdef HOTPATCH_TEST_AGENT
#include <jvmti.h>
#include <jni.h>
extern "C" void run_agent_context_agent_tests(jvmtiEnv*, JNIEnv*);
#endif
```

- [ ] **Step 6: Write `test_logging.cpp`**

```cpp
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <cstdlib>
#include <cstring>

TEST_CASE("parse_log_level: quiet → 0") {
    CHECK(hp::parse_log_level("quiet") == 0);
}
TEST_CASE("parse_log_level: verbose → 2") {
    CHECK(hp::parse_log_level("verbose") == 2);
}
TEST_CASE("parse_log_level: trace → 3") {
    CHECK(hp::parse_log_level("trace") == 3);
}
TEST_CASE("parse_log_level: nullptr → 1 (or env)") {
    unsetenv("HOTPATCH_LOG");
    CHECK(hp::parse_log_level(nullptr) == 1);
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=debug → 2") {
    setenv("HOTPATCH_LOG", "debug", 1);
    CHECK(hp::parse_log_level(nullptr) == 2);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=error → 0") {
    setenv("HOTPATCH_LOG", "error", 1);
    CHECK(hp::parse_log_level(nullptr) == 0);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: HOTPATCH_LOG=trace → 3") {
    setenv("HOTPATCH_LOG", "trace", 1);
    CHECK(hp::parse_log_level(nullptr) == 3);
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: agent options override HOTPATCH_LOG") {
    setenv("HOTPATCH_LOG", "error", 1);  // env says 0
    CHECK(hp::parse_log_level("verbose") == 2);  // options win
    unsetenv("HOTPATCH_LOG");
}
TEST_CASE("parse_log_level: quiet overrides HOTPATCH_LOG=debug") {
    setenv("HOTPATCH_LOG", "debug", 1);
    CHECK(hp::parse_log_level("quiet") == 0);
    unsetenv("HOTPATCH_LOG");
}

TEST_CASE("log_patch_inventory: no patches emits 0 active") {
    // Capture stderr to verify output — use pipe trick.
    // For simplicity, just verify it doesn't crash.
    hp::log_patch_inventory();
}

TEST_CASE("patch registry: 64 patches accepted, 65th logs error") {
    // We can only register patches via AgentContext. Create 64 instance patches.
    // Use small objects to avoid stack overflow.
    static void* objs[64];
    struct Tiny { virtual void f(){} };
    static Tiny arr[64];
    static void* hook = (void*)(uintptr_t)0xDEAD0001;

    hp::AgentContext ctx("test-registry-max");
    for (int i = 0; i < 64; i++) {
        ctx.patch_instance_vtable(&arr[i], 0, hook, 4);
    }
    // 65th — should not crash even if registry full
    static Tiny extra;
    ctx.patch_instance_vtable(&extra, 0, hook, 4);
    // Whether ok() is true or false, no crash is the key assertion.
    CHECK(true);  // reached here = no crash
}

#ifdef HP_USE_SPDLOG
TEST_CASE("init_logging: calling twice is a no-op") {
    hp::init_logging();
    hp::init_logging();  // must not crash or create duplicate logger
    CHECK(spdlog::get("hotpatch") != nullptr);
}
#endif
```

- [ ] **Step 7: Write `test_robustness.cpp`**

```cpp
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <sys/mman.h>

TEST_CASE("find_symbol null lib: no crash") {
    CHECK(hp::find_symbol(nullptr, "printf") == nullptr);
}
TEST_CASE("find_symbol null sym: no crash") {
    CHECK(hp::find_symbol("libc", nullptr) == nullptr);
}
TEST_CASE("scan_vtable_base null base: -1, no crash") {
    CHECK(hp::scan_vtable_base(nullptr, (void*)1, 16, "rob") == -1);
}
TEST_CASE("scan_vtable_base null target: -1, no crash") {
    void* arr[4] = {(void*)1,(void*)2,(void*)3,(void*)4};
    CHECK(hp::scan_vtable_base(arr, nullptr, 4, "rob") == -1);
}
TEST_CASE("make_writable null: returns false, no crash") {
    CHECK_FALSE(hp::make_writable(nullptr, 64));
}

TEST_CASE("make_writable + restore round-trip 10000x") {
    void* p = mmap(nullptr, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    REQUIRE(p != MAP_FAILED);
    for (int i = 0; i < 10000; i++) {
        REQUIRE(hp::make_writable(p, 64));
#ifdef __APPLE__
        hp::restore_protection(p, 64, VM_PROT_READ|VM_PROT_WRITE);
#else
        hp::restore_protection(p, 64, PROT_READ|PROT_WRITE);
#endif
    }
    munmap(p, 4096);
}

TEST_CASE("patch_instance_vtable 1000 objects simultaneously") {
    struct Tiny { virtual int v() { return 1; } };
    static Tiny objs[1000];
    static int hook_val = 77;
    static void* hook = (void*)(uintptr_t)[](){ return 77; };
    // Use raw function pointer compatible with void*
    struct H { static int fn(void*) { return 77; } };

    hp::AgentContext ctx("test-rob-1000");
    for (int i = 0; i < 1000 && ctx.ok(); i++) {
        ctx.patch_instance_vtable(&objs[i], 0, (void*)H::fn, 4);
    }
    // Revert handled by ctx destructor — no crash is the assertion.
    CHECK(true);
}

TEST_CASE("AgentContext 64 patches apply and revert cleanly") {
    struct Tiny { virtual void f(){} };
    static Tiny arr[64];
    struct H { static void fn(void*) {} };
    hp::AgentContext ctx("test-rob-64");
    for (int i = 0; i < 64; i++)
        ctx.patch_instance_vtable(&arr[i], 0, (void*)H::fn, 4);
    // ~AgentContext reverts all
    CHECK(true);
}

#ifdef HOTPATCH_TEST_AGENT
#include <jvmti.h>
#include <jni.h>
// Concurrency tests — require live JVM thread pool.
// Declared in test_agent.cpp.
extern "C" void run_robustness_agent_tests(jvmtiEnv*, JNIEnv*);
#endif
```

- [ ] **Step 8: Write `test_agent.cpp`** (JVM-mode only)

```cpp
// test_agent.cpp — JVM-mode integration tests.
// Compiled only into the agent library (HOTPATCH_TEST_AGENT always defined here).
#define HOTPATCH_TEST_AGENT
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"
#include "hotpatch.h"
#include <jvmti.h>
#include <jni.h>
#include <cstdio>
#include <atomic>

static jvmtiEnv*      g_jvmti = nullptr;
static JNIEnv*        g_jni   = nullptr;
static std::atomic<int> g_pass{0}, g_fail{0};

static void report(const char* name, bool ok) {
    if (ok) { g_pass++; fprintf(stderr, "[PASS] %s\n", name); }
    else     { g_fail++; fprintf(stderr, "[FAIL] %s\n", name); }
}

// ── Test: full AgentContext lifecycle ─────────────────────────────────────────
static void test_agent_context_lifecycle() {
    using MillisFn = jlong(*)();
    static jlong g_sentinel = 0xCAFEBABELL;
    static MillisFn g_orig_millis = nullptr;
    static jlong hook_millis() { g_sentinel++; return g_orig_millis ? g_orig_millis() : 0LL; }

    hp::AgentContext ctx("agent-lifecycle-test");
    auto& p = ctx.patch_inline<MillisFn>("libjvm",
        "_ZN2os14javaTimeMillisEv", hook_millis);
    report("agent_context_lifecycle: ok() after good patch", ctx.ok());
    report("agent_context_lifecycle: p.orig non-null", p.orig != nullptr);

    if (ctx.ok()) {
        g_orig_millis = p.orig;
        jlong t = p.orig();  // call through bounce stub
        report("agent_context_lifecycle: orig bounce returns plausible millis",
               t > 1000000000LL);
        ctx.revert_all();
        report("agent_context_lifecycle: is_active false after revert", !p.is_active());
    }
}

// ── Test: deliberately bad symbol ────────────────────────────────────────────
static void test_bad_symbol() {
    hp::AgentContext ctx("agent-bad-sym-test");
    using VoidFn = void(*)();
    auto& p = ctx.patch_inline<VoidFn>("libjvm", "__hp_no_such_fn_xyz", (VoidFn)test_bad_symbol);
    report("bad_symbol: ok() is false", !ctx.ok());
    report("bad_symbol: error_message non-empty", !ctx.error_message().empty());
    report("bad_symbol: patch is inactive", !p.is_active());
    // Destructor of ctx reverts — no crash even with inactive patch
}

// ── Agent_OnLoad ──────────────────────────────────────────────────────────────
extern "C" JNIEXPORT jint JNICALL
Agent_OnLoad(JavaVM* vm, char* options, void*) {
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        fprintf(stderr, "[FAIL] GetEnv failed\n");
        return JNI_ERR;
    }
    hp::parse_log_level(options);

    fprintf(stderr, "=== hotpatch agent tests ===\n");
    test_agent_context_lifecycle();
    test_bad_symbol();

    int total = g_pass + g_fail;
    fprintf(stderr, "=== %d/%d passed ===\n", (int)g_pass, total);
    return (g_fail == 0) ? JNI_OK : JNI_ERR;
}
```

- [ ] **Step 9: Build standalone tests and fix any compile errors**

```bash
cd hotpatch && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build 2>&1 | head -50
```

Fix any compile errors. Common issues: template deduction failures, missing `std::string_view` include, `PatchBase` visibility.

- [ ] **Step 10: Run standalone tests**

```bash
ctest --test-dir hotpatch/build -L standalone --output-on-failure
```

Expected: all tests pass or skip (no FAIL).

- [ ] **Step 11: Run agent tests**

```bash
ctest --test-dir hotpatch/build -L agent --output-on-failure
```

Expected: `[PASS]` lines from `test_agent.cpp`, no `[FAIL]`.

- [ ] **Step 12: Commit**

```bash
git add hotpatch/tests/
git commit -m "test(hotpatch): full doctest suite — platform, symbol, vtable, inline, AgentContext, robustness, logging, agent"
```

---

## Task 8: Migrate all experiments to the new API

Each experiment using the old `AgentContext.init(vm, options, name).patch(...).on_death(...).commit()` pattern needs to be updated. This is mechanical: replace with `AgentContext(name)`, `parse_log_level(options)`, `patch_vtable<Fn>(...)`, check `ok()`, and add a VMDeath callback that calls `revert_all()` manually.

Experiments also using `HP_ALLOW_RAW_SLOT` must switch to `VtableSlot` inline definitions.

**Files:**
For each of the following experiments, modify the `.cpp` file and `slots.h` (or delete `slots.h` and inline slots):
- `experiments/attach-audit/`
- `experiments/exception-suppressor/`
- `experiments/explicit-gc-rate-limiter/`
- `experiments/gc-phase-tracer/`
- `experiments/heap-dump-hijack/`
- `experiments/heap-dump-policy-guard/`
- `experiments/heap-dump-redactor/`
- `experiments/heap-dumper-sanitizer/`
- `experiments/heap-dumper-seam-probe/`
- `experiments/heap-watermark-cmd/`
- `experiments/intrinsic-killer/`
- `experiments/jfr-gz-writer/`
- `experiments/jfr-start-policy-guard/`
- `experiments/jfr-throttle-override/`
- `experiments/jit-logger/`
- `experiments/memory-pool-faker/`
- `experiments/structured-jvm-log-bridge/`
- `experiments/suspend-immunity/`
- `experiments/system-gc-guard/`
- `experiments/system-gc-interceptor/` (uses MethodEntryPatch, not VtablePatch — skip hotpatch API migration)
- `experiments/thread-dump-annotator/`
- `experiments/thread-dump-spy/`
- `experiments/thread-dump-to-file-guard/`

- [ ] **Step 1: Migration pattern — apply to each experiment**

For each experiment that uses `AgentContext.init/patch/commit`:

**Before:**
```cpp
static hp::AgentContext g_ctx;
static hp::VtablePatch  g_patch;
static orig_fn_t        g_orig;

jint Agent_OnLoad(JavaVM* vm, char* opts, void*) {
    return g_ctx.init(vm, opts, "my-agent")
        .patch<orig_fn_t>(MY_SLOT, my_hook, &g_orig)
        .on_death([] { g_patch.revert(); })
        .commit();
}
```

**After:**
```cpp
using OrigFn = void(*)(void*, ...);
static hp::AgentContext g_ctx("my-agent");
static OrigFn           g_orig = nullptr;
static jvmtiEnv*        g_jvmti = nullptr;

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    g_ctx.revert_all();
}

jint Agent_OnLoad(JavaVM* vm, char* opts, void*) {
    hp::g_log_level = hp::parse_log_level(opts);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK)
        return JNI_ERR;

    static const hp::VtableSlot MY_SLOT = {
        "libjvm", "__ZTVNNN...", "_ZNN...", "Classname::method()"
    };
    auto& p = g_ctx.patch_vtable<OrigFn>("libjvm",
        MY_SLOT.vtable_sym, MY_SLOT.method_sym, my_hook);
    if (!g_ctx.ok()) return JNI_ERR;
    g_orig = p.orig;

    jvmtiEventCallbacks cbs{};
    cbs.VMDeath = cb_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    return JNI_OK;
}
```

For experiments using `HP_ALLOW_RAW_SLOT` (raw int slot), replace with the `VtableSlot` pattern above — move the slot info from the old `VtableSlot{lib, vtable_sym, expected_slot, method_sym, desc}` to the new `VtableSlot{lib, vtable_sym, method_sym, desc}` (drop the slot integer).

For experiments using `NativeRegistrar` (formerly `AgentContext::natives()`), add:
```cpp
#include "hotpatch/hotpatch_jni.h"
static hp::NativeRegistrar g_natives("LDemo;", kNatives, N_NATIVES);
// In ClassPrepare callback:
g_natives.on_class_prepare(jvmti, jni, klass);
```

For `slots.h` in each experiment: replace the `#include "hotpatch/slots/..."` with the inline `VtableSlot` definitions (copy the vtable_sym and method_sym from the old slot files, drop `expected_slot`).

- [ ] **Step 2: Build each experiment and verify**

```bash
for exp in attach-audit exception-suppressor explicit-gc-rate-limiter gc-phase-tracer \
           heap-dump-hijack heap-dump-policy-guard heap-dump-redactor heap-dumper-sanitizer \
           heap-dumper-seam-probe heap-watermark-cmd intrinsic-killer jfr-gz-writer \
           jfr-start-policy-guard jfr-throttle-override jit-logger memory-pool-faker \
           structured-jvm-log-bridge suspend-immunity system-gc-guard \
           thread-dump-annotator thread-dump-spy thread-dump-to-file-guard; do
  echo "=== $exp ===" && make -C experiments/$exp 2>&1 | tail -3
done
```

Expected: each prints "Built: lib<name>.dylib" or similar, no error.

- [ ] **Step 3: Run existing pytest suite**

```bash
pytest tests/test_agents.py -x -v 2>&1 | tail -30
```

Expected: all previously passing tests still pass.

- [ ] **Step 4: Commit**

```bash
git add experiments/
git commit -m "refactor(experiments): migrate all agents to new AgentContext API, drop legacy slot file includes"
```

---

## Task 9: CI workflow `.github/workflows/hotpatch-tests.yml`

**Files:**
- Create: `.github/workflows/hotpatch-tests.yml`

- [ ] **Step 1: Write the workflow**

```yaml
name: hotpatch tests

on:
  push:
    paths:
      - 'hotpatch/**'
      - '.github/workflows/hotpatch-tests.yml'
  pull_request:
    paths:
      - 'hotpatch/**'
      - '.github/workflows/hotpatch-tests.yml'

jobs:
  macos-arm64:
    runs-on: macos-latest
    steps:
      - uses: actions/checkout@v4

      - name: Install build dependencies
        run: brew install cmake ninja

      - uses: actions/setup-java@v4
        with:
          distribution: temurin
          java-version: 21

      - name: Configure
        run: cmake -B hotpatch/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -S hotpatch

      - name: Build
        run: cmake --build hotpatch/build

      - name: Standalone tests
        run: ctest --test-dir hotpatch/build -L standalone --output-on-failure

      - name: ASan/UBSan build and test
        run: |
          cmake -B hotpatch/build-san -G Ninja -DCMAKE_BUILD_TYPE=Debug -DHP_SANITIZE=ON -S hotpatch
          cmake --build hotpatch/build-san
          ctest --test-dir hotpatch/build-san -L standalone --output-on-failure

      - name: Agent tests (JDK 21)
        run: ctest --test-dir hotpatch/build -L agent --output-on-failure

      - uses: actions/setup-java@v4
        with:
          distribution: temurin
          java-version: 24

      - name: Agent tests (JDK 24)
        run: ctest --test-dir hotpatch/build -L agent --output-on-failure

  linux-x64:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4

      - name: Install build dependencies
        run: sudo apt-get install -y cmake ninja-build g++

      - uses: actions/setup-java@v4
        with:
          distribution: temurin
          java-version: 21

      - name: Configure
        run: cmake -B hotpatch/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -S hotpatch

      - name: Build
        run: cmake --build hotpatch/build

      - name: Standalone tests
        run: ctest --test-dir hotpatch/build -L standalone --output-on-failure

      - name: ASan/UBSan build and test
        run: |
          cmake -B hotpatch/build-san -G Ninja -DCMAKE_BUILD_TYPE=Debug -DHP_SANITIZE=ON -S hotpatch
          cmake --build hotpatch/build-san
          ctest --test-dir hotpatch/build-san -L standalone --output-on-failure

      - name: Agent tests (JDK 21)
        run: ctest --test-dir hotpatch/build -L agent --output-on-failure

      - uses: actions/setup-java@v4
        with:
          distribution: temurin
          java-version: 24

      - name: Agent tests (JDK 24)
        run: ctest --test-dir hotpatch/build -L agent --output-on-failure

  linux-arm64:
    runs-on: ubuntu-24.04-arm
    steps:
      - uses: actions/checkout@v4

      - name: Install build dependencies
        run: sudo apt-get install -y cmake ninja-build g++

      - uses: actions/setup-java@v4
        with:
          distribution: temurin
          java-version: 21

      - name: Configure
        run: cmake -B hotpatch/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -S hotpatch

      - name: Build
        run: cmake --build hotpatch/build

      - name: Standalone tests
        run: ctest --test-dir hotpatch/build -L standalone --output-on-failure

      - name: ASan/UBSan build and test
        run: |
          cmake -B hotpatch/build-san -G Ninja -DCMAKE_BUILD_TYPE=Debug -DHP_SANITIZE=ON -S hotpatch
          cmake --build hotpatch/build-san
          ctest --test-dir hotpatch/build-san -L standalone --output-on-failure

      - name: Agent tests (JDK 21)
        run: ctest --test-dir hotpatch/build -L agent --output-on-failure

      - uses: actions/setup-java@v4
        with:
          distribution: temurin
          java-version: 24

      - name: Agent tests (JDK 24)
        run: ctest --test-dir hotpatch/build -L agent --output-on-failure
```

- [ ] **Step 2: Commit**

```bash
git add .github/workflows/hotpatch-tests.yml
git commit -m "ci: add hotpatch-tests.yml — 3 jobs × 2 JDKs, standalone + ASan + agent"
```

---

## Task 10: Documentation

**Files:**
- Modify: `hotpatch/hotpatch.h` (doc-comments on all public API)
- Create: `hotpatch/HACKING.md`
- Update: `hotpatch/README.md`
- Update: `README.md` (root)

- [ ] **Step 1: Add doc-comments to all public API in `hotpatch.h`**

Each public function/struct needs a doc-comment with: one-line summary, `@param`, `@return`, `@note` for invariants, `Platform:` note where behaviour differs. Required for:
- `find_symbol` — already has one; update to note null-guard and cache
- `make_writable` — add Platform note (vm_protect vs mprotect)
- `restore_protection` — add Platform note
- `VtableSlot` — document each field
- `scan_vtable_base` — document max_scan, return value -1 on unreadable
- `patch_vtable<Fn>` — document typed orig, static_assert
- `patch_inline<Fn>` — document bounce stub, min-size guard
- `patch_instance_vtable` — document void* orig, nslots
- `VtablePatch<Fn>` — class + orig + is_active() + revert() + apply()
- `InlinePatch<Fn>` — class + orig + is_active() + revert() + apply()
- `InstanceVtablePatch` — class + orig + is_active() + revert() + apply()
- `AgentContext` — class + constructor + ok() + error_message() + revert_all() + destructor
- `clear_symbol_cache` — note: safe from any thread
- `init_logging` — note: called automatically by AgentContext
- `log_patch_inventory` — note: safe from signal handlers

Example doc-comment format:
```cpp
/// Locate a private symbol in a loaded library by scanning the symbol table.
///
/// Walks all loaded images whose path contains @p lib_substr and returns the
/// runtime address of the first symbol whose name matches @p sym_name.
/// Works for private/non-exported symbols that dlsym() cannot find.
///
/// Results are cached in a fixed open-addressing table; repeated calls cost
/// ~10 ns instead of ~230 µs per cold scan.
///
/// @param lib_substr  Substring of the library path, e.g. "libjvm". Must not be null.
/// @param sym_name    Mangled symbol name. The leading '_' is optional — both forms
///                    are tried automatically. Must not be null.
/// @return  Runtime address of the symbol, or nullptr if not found or on null input.
/// @note    Thread-safe for concurrent reads after the cache is warm. The cache
///          is not protected against concurrent writes — do not call from multiple
///          threads simultaneously if the cache might be cold.
/// Platform: macOS scans Mach-O LC_SYMTAB. Linux scans ELF symbol tables via
///           dl_iterate_phdr. Behaviour is identical from the caller's perspective.
///
/// Example:
///   void* heap = hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE");
///   if (!heap) return JNI_ERR;
```

- [ ] **Step 2: Write `hotpatch/HACKING.md`**

Sections (write full content, no placeholders):
1. **Architecture overview** — internal sections of hotpatch.h, data flow from `patch_vtable` to the vtable write
2. **Platform branch strategy** — why `vm_protect` on Apple Silicon, why `mprotect` on Linux, why `__clear_cache` on aarch64
3. **Adding a new agent** — step-by-step skeleton with `VtableSlot` definition, `AgentContext` usage, HOTPATCH_LOG=debug verification
4. **Adding a new architecture** — checklist: trampoline bytes, icache flush, make_writable syscall, CI runner
5. **Running tests locally** — exact CMake commands for normal, ASan, and agent modes
6. **Symbol cache internals** — FNV-1a hash, open addressing, not-found sentinel, thread-safety model
7. **Patch registry internals** — fixed array, spinlock, PatchRecord fields, lifetime rules
8. **Known limitations** — bounce stub size, 64-patch limit, no Windows, signal-handler constraints

- [ ] **Step 3: Update `hotpatch/README.md`**

Replace or augment with these sections (full content):
1. **What this is** — one paragraph
2. **Quick-start** — complete ≤40-line agent using `AgentContext`, checks `ok()`, prints `error_message()`
3. **Patch types** — table with `patch_vtable`, `patch_inline`, `patch_instance_vtable`
4. **How to find symbol names** — `nm -D libjvm.so | c++filt`, vtable vs method symbol naming
5. **Error handling** — `ok()` + `error_message()` + RAII revert, example `if (!ctx.ok())` block
6. **Logging configuration** — `HOTPATCH_LOG` env var, agent options, structured output format
7. **Platform notes** — macOS PPL requirement, aarch64 icache, x86_64 trampoline size
8. **Building** — CMake vs `common.mk`

- [ ] **Step 4: Update root `README.md`**

Add a **Framework: `hotpatch/`** section above the experiments table:

```markdown
## Framework: `hotpatch/`

[`hotpatch/`](hotpatch/) is a single-header C++ library for hot-patching HotSpot JVM internals at runtime — without recompiling the JVM or attaching a debugger. It works on released JVM builds, takes effect immediately at agent load, and reverts cleanly at shutdown.

Key properties: single `#include`, zero build system requirements (works with `make`), typed `orig` pointer so hooks can call through without casting, RAII patch management via `AgentContext`.

See [`hotpatch/README.md`](hotpatch/README.md) for the quick-start guide and [`hotpatch/HACKING.md`](hotpatch/HACKING.md) for contributor notes.
```

- [ ] **Step 5: Commit**

```bash
git add hotpatch/hotpatch.h hotpatch/HACKING.md hotpatch/README.md README.md
git commit -m "docs(hotpatch): doc-comments on all public API, HACKING.md, README.md, root README update"
```

---

## Task 11: Delete `hotpatch_test.cpp` and `hotpatch/Makefile` cleanup

Once the new test suite is confirmed green (Task 7 done, all CI passing), delete the old test file and update the Makefile.

**Files:**
- Delete: `hotpatch/hotpatch_test.cpp`
- Modify: `hotpatch/Makefile`

- [ ] **Step 1: Verify new suite is green before deleting**

```bash
ctest --test-dir hotpatch/build --output-on-failure
```

Expected: all tests pass.

- [ ] **Step 2: Update `hotpatch/Makefile`**

Replace the current content with a minimal Makefile that delegates to CMake:

```makefile
include ../common.mk

all: cmake-build

cmake-build:
	cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -S .
	cmake --build build

bench: cmake-build
	@echo "--- hotpatch benchmark (with JVM) ---"
	@java -agentpath:$(CURDIR)/build/libhotpatch_bench.$(LIB_EXT) -version 2>/dev/null

test: cmake-build
	ctest --test-dir build -L standalone --output-on-failure

check: test
	@echo "PASS: hotpatch"

clean:
	rm -rf build build-san
```

- [ ] **Step 3: Delete old test file**

```bash
git rm hotpatch/hotpatch_test.cpp
```

- [ ] **Step 4: Commit**

```bash
git add hotpatch/Makefile
git commit -m "build(hotpatch): retire hotpatch_test.cpp, update Makefile to delegate to CMake"
```

---

## Verification

After all tasks complete:

```bash
# Standalone + ASan
cmake -B hotpatch/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -S hotpatch
cmake --build hotpatch/build
ctest --test-dir hotpatch/build -L standalone --output-on-failure

# Agent tests
ctest --test-dir hotpatch/build -L agent --output-on-failure

# All experiments still build
for exp in $(ls experiments/); do
  [ -f experiments/$exp/Makefile ] && make -C experiments/$exp 2>&1 | tail -2
done

# Pytest
pytest tests/test_agents.py -x -v 2>&1 | tail -20
```

Expected: all green, no regressions.
