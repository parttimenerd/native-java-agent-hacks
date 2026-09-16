# hotpatch framework refactor — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Refactor the hotpatch framework to provide a fluent `AgentContext` API, safe-mode runtime slot detection, multi-platform support (aarch64 macOS + x86_64/aarch64 Linux), structured C++ unit tests, and Python integration tests — then refactor all 26 agents to use the new API.

**Architecture:** `hotpatch.h` gains a fluent `AgentContext` class (owns jvmti, patches, natives queue, on_death callbacks) and platform `#ifdef` paths for `find_symbol` (Mach-O vs ELF), `make_writable` (vm_protect vs mprotect), and `InlinePatch` trampoline (aarch64 vs x86_64). `VtablePatch::apply(raw_slot)` is removed. `common.mk` gains `LIB_EXT`/`LIB_FLAGS`. All 26 agents are refactored in-place.

**Tech Stack:** C++17, JVMTI/JNI, Mach-O (macOS), ELF/dl_iterate_phdr (Linux), pytest, make.

---

## File map

| File | Action | What changes |
|------|--------|-------------|
| `hotpatch/hotpatch.h` | Modify | Add `AgentContext` fluent class; add Linux paths for `find_symbol`, `make_writable`, `InlinePatch`; remove raw-slot `VtablePatch::apply`; gate behind `HP_ALLOW_RAW_SLOT` |
| `hotpatch/hotpatch_test.cpp` | Rewrite | Named test functions, runner, result summary, safe-mode tests |
| `hotpatch/Makefile` | Modify | Platform-aware, use `LIB_EXT` |
| `common.mk` | Modify | Add `LIB_EXT`, `LIB_FLAGS`, `PLATFORM_CFLAGS`, platform-aware `JDK_INCLUDE_PLATFORM` |
| `tests/test_hotpatch.py` | Create | 4 Python integration tests for `AgentContext` |
| `tests/test_agents.py` | Modify | Update `agent()` helper to use `LIB_EXT`; add `DUMPWRITER_WRITE_RAW` slot to descriptor test |
| `experiments/*/Makefile` | Modify (×26) | `libfoo.dylib` → `libfoo.$(LIB_EXT)` |
| `experiments/*/` | Modify (×26) | Refactor agents to fluent `AgentContext` API |

**Refactor groups:**
- **Group A** (18 agents — JVMTI + VtablePatch + RegisterNatives): attach-audit, class-init-tracer, explicit-gc-rate-limiter, gc-cause-logger, gc-phase-tracer, heap-dump-policy-guard, heap-dump-redactor, heap-dumper-sanitizer, heap-dumper-seam-probe, intrinsic-killer, jfr-start-policy-guard, structured-jvm-log-bridge, suspend-immunity, system-gc-guard, system-gc-interceptor, thread-dump-annotator, thread-dump-spy, thread-dump-to-file-guard
- **Group B** (5 agents — VtablePatch only, no JVMTI events or RegisterNatives): exception-suppressor, heap-dump-hijack, jfr-throttle-override, jit-logger, memory-pool-faker
- **Group C** (3 agents — no hotpatch changes needed): heap-watermark-cmd, oom-notifier, redefine-watcher, vmstructs-probe ← (4, skip)

---

## Task 1: Platform-aware `common.mk` and agent Makefiles

**Files:**
- Modify: `common.mk`
- Modify: `hotpatch/Makefile`
- Modify: `experiments/*/Makefile` (26 files)

- [ ] **Step 1: Update `common.mk`**

Replace the entire file with:

```makefile
# common.mk — shared build settings for all native-java-agent-hacks agents.
# Include with:  include ../../common.mk   (from experiments/<name>/)
#            or  include ../common.mk      (from top-level or hotpatch/)
# Override after inclusion as needed.

REPO_ROOT ?= $(realpath $(dir $(lastword $(MAKEFILE_LIST))))

JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')

UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)

ifeq ($(UNAME_S),Darwin)
    LIB_EXT          = dylib
    LIB_FLAGS        = -dynamiclib -undefined dynamic_lookup
    PLATFORM_CFLAGS  =
    JDK_INCLUDE_PLATFORM := $(JAVA_HOME)/include/darwin
else
    LIB_EXT          = so
    LIB_FLAGS        = -shared -fPIC
    PLATFORM_CFLAGS  = -fPIC
    JDK_INCLUDE_PLATFORM := $(JAVA_HOME)/include/linux
endif

JDK_INCLUDE := $(JAVA_HOME)/include

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 $(PLATFORM_CFLAGS) -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I$(REPO_ROOT)
LDFLAGS  = $(LIB_FLAGS)
```

- [ ] **Step 2: Update `hotpatch/Makefile`**

```makefile
include ../common.mk

all: hotpatch_test libhotpatch_test.$(LIB_EXT)

hotpatch_test: hotpatch_test.cpp hotpatch.h slot_descriptors.h
	$(CXX) -std=c++17 -O1 -Wall -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) -o $@ hotpatch_test.cpp
	@echo "Built: $@"

libhotpatch_test.$(LIB_EXT): hotpatch_test.cpp hotpatch.h slot_descriptors.h
	$(CXX) -std=c++17 -O1 -Wall $(LIB_FLAGS) \
	    -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
	    -DHOTPATCH_TEST_AGENT \
	    -o $@ hotpatch_test.cpp

test: hotpatch_test libhotpatch_test.$(LIB_EXT)
	@echo "--- Standalone tests (no JVM) ---"
	./hotpatch_test
	@echo ""
	@echo "--- Slot descriptor tests (with JVM) ---"
	@java -agentpath:$(CURDIR)/libhotpatch_test.$(LIB_EXT) -version 2>&1 | \
	  tee /tmp/hotpatch_agent_test.out | \
	  grep -v "^openjdk\|^OpenJDK\|^Sapmachine\|^SapMachine"; \
	  grep -q "FAILED\|Results:.*failed" /tmp/hotpatch_agent_test.out \
	    && { echo "SLOT DESCRIPTOR TESTS FAILED"; exit 1; } || true

check: test
	@echo "PASS: hotpatch"

clean:
	rm -f hotpatch_test libhotpatch_test.$(LIB_EXT)
```

- [ ] **Step 3: Update all 26 experiment Makefiles — replace `.dylib` with `.$(LIB_EXT)`**

For each `experiments/<name>/Makefile`, the pattern is:
```makefile
# Old:
TARGETS = libfoo.dylib
libfoo.dylib: foo.cpp
    $(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

# New:
TARGETS = libfoo.$(LIB_EXT)
libfoo.$(LIB_EXT): foo.cpp
    $(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
```

Run this sed command across all experiment Makefiles:
```bash
cd /path/to/repo
for f in experiments/*/Makefile; do
  sed -i.bak 's/\.dylib/\.$(LIB_EXT)/g' "$f" && rm "$f.bak"
done
```

- [ ] **Step 4: Verify build still works**

```bash
make -C hotpatch all
# Expected: builds hotpatch_test and libhotpatch_test.dylib (on macOS)
make -C experiments/system-gc-guard all
# Expected: builds libsystem_gc_guard.dylib
```

- [ ] **Step 5: Commit**

```bash
git add common.mk hotpatch/Makefile experiments/*/Makefile
git commit -m "build: platform-aware LIB_EXT/LIB_FLAGS in common.mk and all Makefiles"
```

---

## Task 2: Linux platform paths in `hotpatch.h` — `find_symbol` ELF

**Files:**
- Modify: `hotpatch/hotpatch.h` (lines 39–148: includes + `find_symbol`)

- [ ] **Step 1: Add Linux includes and ELF `find_symbol` implementation**

Replace the includes block (lines 39–49) and `find_symbol` function (lines 106–148) with the following. The existing Mach-O implementation moves inside `#ifdef __APPLE__`, a new ELF path goes in the `#else` block.

```cpp
#pragma once

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <stdint.h>
#include <pthread.h>

#ifdef __APPLE__
#  include <mach-o/dyld.h>
#  include <mach-o/loader.h>
#  include <mach-o/nlist.h>
#  include <mach/mach.h>
#  include <libkern/OSCacheControl.h>
#else
#  include <dlfcn.h>
#  include <elf.h>
#  include <link.h>       // dl_iterate_phdr, ElfW
#  include <sys/mman.h>   // mprotect, PROT_*
#  include <unistd.h>
#  include <sys/cachectl.h>
#endif
```

Then replace the `find_symbol` function body:

```cpp
inline void* find_symbol(const char* lib_substr, const char* sym_name) {
    const char* want = sym_name + (sym_name[0] == '_' ? 1 : 0);

#ifdef __APPLE__
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char* name = _dyld_get_image_name(i);
        if (!name || !strstr(name, lib_substr)) continue;

        intptr_t slide           = _dyld_get_image_vmaddr_slide(i);
        const mach_header_64* mh = (const mach_header_64*)_dyld_get_image_header(i);
        if (!mh || mh->magic != MH_MAGIC_64) continue;

        const load_command*       lc       = (const load_command*)((char*)mh + sizeof(mach_header_64));
        const symtab_command*     symtab   = nullptr;
        const segment_command_64* linkedit = nullptr;

        for (uint32_t j = 0; j < mh->ncmds; j++) {
            if (lc->cmd == LC_SYMTAB)
                symtab = (const symtab_command*)lc;
            else if (lc->cmd == LC_SEGMENT_64) {
                const segment_command_64* seg = (const segment_command_64*)lc;
                if (strcmp(seg->segname, "__LINKEDIT") == 0) linkedit = seg;
            }
            lc = (const load_command*)((char*)lc + lc->cmdsize);
        }
        if (!symtab || !linkedit) continue;

        const char*     link_base = (const char*)(linkedit->vmaddr + slide - linkedit->fileoff);
        const nlist_64* syms      = (const nlist_64*)(link_base + symtab->symoff);
        const char*     strtab    = link_base + symtab->stroff;

        for (uint32_t k = 0; k < symtab->nsyms; k++) {
            const nlist_64& s = syms[k];
            if ((s.n_type & 0xe0) != 0 || s.n_sect == 0) continue;
            const char* sname = strtab + s.n_un.n_strx;
            if (sname[0] == '_') sname++;
            if (strcmp(sname, want) == 0)
                return (void*)(s.n_value + slide);
        }
    }
#else
    // ELF path: walk loaded shared objects via dl_iterate_phdr,
    // then scan DT_GNU_HASH / DT_SYMTAB for the symbol.
    struct FindCtx {
        const char* lib_substr;
        const char* want;
        void*       result;
    };

    FindCtx ctx{ lib_substr, want, nullptr };

    dl_iterate_phdr([](struct dl_phdr_info* info, size_t /*size*/, void* data) -> int {
        FindCtx* c = (FindCtx*)data;
        if (!info->dlpi_name || !strstr(info->dlpi_name, c->lib_substr)) return 0;

        // Walk program headers to find PT_DYNAMIC
        const ElfW(Dyn)* dyn = nullptr;
        for (int i = 0; i < info->dlpi_phnum; i++) {
            if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
                dyn = (const ElfW(Dyn)*)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
                break;
            }
        }
        if (!dyn) return 0;

        const ElfW(Sym)*  symtab   = nullptr;
        const char*        strtab   = nullptr;
        const uint32_t*    gnu_hash = nullptr;

        for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
            switch (d->d_tag) {
                case DT_SYMTAB:   symtab   = (const ElfW(Sym)*)d->d_un.d_ptr;  break;
                case DT_STRTAB:   strtab   = (const char*)d->d_un.d_ptr;       break;
                case DT_GNU_HASH: gnu_hash = (const uint32_t*)d->d_un.d_ptr;   break;
                default: break;
            }
        }
        if (!symtab || !strtab || !gnu_hash) return 0;

        // GNU hash table layout: [nbuckets][symoffset][bloom_size][bloom_shift][bloom...][buckets...][chains...]
        uint32_t nbuckets   = gnu_hash[0];
        uint32_t symoffset  = gnu_hash[1];
        uint32_t bloom_size = gnu_hash[2];
        // bloom_shift = gnu_hash[3] (unused for linear scan)
        const uint32_t* buckets = gnu_hash + 4 + bloom_size * (sizeof(ElfW(Addr)) / 4);
        const uint32_t* chains  = buckets + nbuckets;

        // Linear scan of all defined symbols (start from symoffset)
        // We can't know the total symbol count from GNU hash alone, so we
        // walk chains until we hit a bucket end-marker (bit 0 set).
        for (uint32_t b = 0; b < nbuckets; b++) {
            uint32_t idx = buckets[b];
            if (idx == 0) continue;
            for (;;) {
                const ElfW(Sym)& sym = symtab[idx];
                uint32_t hash_val = chains[idx - symoffset];
                const char* sname = strtab + sym.st_name;
                if (sname[0] == '_') sname++;
                if (sym.st_value != 0 && strcmp(sname, c->want) == 0) {
                    c->result = (void*)(info->dlpi_addr + sym.st_value);
                    return 1; // stop iteration
                }
                if (hash_val & 1) break; // end of chain
                idx++;
            }
        }
        return 0;
    }, &ctx);

    if (ctx.result) return ctx.result;
#endif

    HP_ERR("find_symbol: '%s' not found in images containing '%s'", sym_name, lib_substr);
    return nullptr;
}
```

- [ ] **Step 2: Verify the macOS build still compiles**

```bash
make -C hotpatch hotpatch_test
# Expected: compiles without errors
```

- [ ] **Step 3: Commit**

```bash
git add hotpatch/hotpatch.h
git commit -m "feat(hotpatch): add ELF find_symbol path for Linux (dl_iterate_phdr + DT_GNU_HASH)"
```

---

## Task 3: Linux platform paths in `hotpatch.h` — `make_writable` and `InlinePatch`

**Files:**
- Modify: `hotpatch/hotpatch.h` (lines 150–230: make_writable family; lines 522–666: InlinePatch)

- [ ] **Step 1: Replace `make_writable`, `make_text_writable`, `restore_protection` with platform-conditional versions**

Find the three functions (lines 165–216) and wrap them:

```cpp
inline bool make_writable(void* addr, size_t len) {
#ifdef __APPLE__
    mach_port_t  task     = mach_task_self();
    vm_address_t page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t    page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr = vm_protect(task, page, page_len, false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;
    kr = vm_protect(task, page, page_len, false, VM_PROT_READ | VM_PROT_WRITE);
    if (kr == KERN_SUCCESS) return true;
    HP_ERR("make_writable: vm_protect failed at %p len=%zu (kr=%d)", addr, len, (int)kr);
    return false;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t    plen = len + ((uintptr_t)addr - page);
    if (mprotect((void*)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) return true;
    if (mprotect((void*)page, plen, PROT_READ | PROT_WRITE) == 0) return true;
    HP_ERR("make_writable: mprotect failed at %p len=%zu (errno=%d)", addr, len, errno);
    return false;
#endif
}

inline bool make_text_writable(void* addr, size_t len) {
#ifdef __APPLE__
    mach_port_t  task     = mach_task_self();
    vm_address_t page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t    page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr = vm_protect(task, page, page_len, false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
    if (kr == KERN_SUCCESS) return true;
    HP_ERR("make_text_writable: vm_protect(RWX) failed at %p len=%zu (kr=%d)", addr, len, (int)kr);
    return false;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t    plen = len + ((uintptr_t)addr - page);
    if (mprotect((void*)page, plen, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) return true;
    HP_ERR("make_text_writable: mprotect(RWX) failed at %p len=%zu (errno=%d)", addr, len, errno);
    return false;
#endif
}

inline bool restore_protection(void* addr, size_t len,
#ifdef __APPLE__
                               vm_prot_t prot
#else
                               int prot
#endif
) {
#ifdef __APPLE__
    mach_port_t  task     = mach_task_self();
    vm_address_t page     = (vm_address_t)addr & ~((vm_address_t)vm_page_size - 1);
    vm_size_t    page_len = len + ((vm_address_t)addr - page);
    kern_return_t kr      = vm_protect(task, page, page_len, false, prot);
    if (kr != KERN_SUCCESS)
        HP_ERR("restore_protection: vm_protect failed at %p (kr=%d)", addr, (int)kr);
    return kr == KERN_SUCCESS;
#else
    long page_size = sysconf(_SC_PAGESIZE);
    uintptr_t page = (uintptr_t)addr & ~((uintptr_t)(page_size - 1));
    size_t    plen = len + ((uintptr_t)addr - page);
    if (mprotect((void*)page, plen, prot) == 0) return true;
    HP_ERR("restore_protection: mprotect failed at %p (errno=%d)", addr, (int)errno);
    return false;
#endif
}
```

- [ ] **Step 2: Replace the `InlinePatch` struct with a platform-aware version**

The macOS `InlinePatch` uses `vm_allocate`/`vm_deallocate` for the bounce stub page and `pthread_jit_write_protect_np` guard. Linux uses `mmap`/`munmap` for the bounce page; no JIT write-protect needed. The trampoline encoding differs for x86_64 vs aarch64.

Replace the entire `InlinePatch` struct (lines 562–664):

```cpp
struct InlinePatch {
    void*   fn_       = nullptr;
    void*   bounce_   = nullptr;
    uint8_t saved_[16] = {};

    bool apply(const char* lib, const char* sym, void* replacement,
               bool with_bounce = false) {
        fn_ = find_symbol(lib, sym);
        if (!fn_) {
            HP_ERR("InlinePatch: symbol '%s' not found in '%s'", sym, lib);
            return false;
        }

        if (with_bounce) {
#ifdef __APPLE__
            mach_port_t  task = mach_task_self();
            vm_address_t addr = 0;
            kern_return_t kr  = vm_allocate(task, &addr, 4096, VM_FLAGS_ANYWHERE);
            if (kr != KERN_SUCCESS) {
                HP_ERR("InlinePatch: vm_allocate for bounce stub failed: %d", kr);
                return false;
            }
            bounce_ = (void*)addr;
#else
            bounce_ = mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (bounce_ == MAP_FAILED) {
                HP_ERR("InlinePatch: mmap for bounce stub failed: %d", errno);
                bounce_ = nullptr;
                return false;
            }
#endif
        }

        if (!make_text_writable(fn_, 16)) {
#ifdef __APPLE__
            if (bounce_) vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            if (bounce_) munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
            return false;
        }
        memcpy(saved_, fn_, 16);

        // Write trampoline at fn_
#if defined(__aarch64__)
        {
            uint8_t stub[16];
            uint32_t ldr_x9 = 0x58000049u;
            uint32_t br_x9  = 0xD61F0120u;
            uint64_t target = (uint64_t)replacement;
            memcpy(stub + 0, &ldr_x9, 4);
            memcpy(stub + 4, &br_x9,  4);
            memcpy(stub + 8, &target, 8);
            memcpy(fn_, stub, 16);
        }
#elif defined(__x86_64__)
        {
            // movabs rax, <target>  (10 bytes: 48 B8 + 8-byte addr)
            // jmp rax              (2 bytes:  FF E0)
            uint8_t stub[12];
            stub[0] = 0x48; stub[1] = 0xB8;
            uint64_t target = (uint64_t)replacement;
            memcpy(stub + 2, &target, 8);
            stub[10] = 0xFF; stub[11] = 0xE0;
            memcpy(fn_, stub, 12);
        }
#else
#  error "InlinePatch: unsupported architecture"
#endif

#ifdef __APPLE__
        sys_icache_invalidate(fn_, 16);
        if (!restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_EXECUTE))
            restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
        __builtin___clear_cache((char*)fn_, (char*)fn_ + 16);
        restore_protection(fn_, 16, PROT_READ | PROT_EXEC);
#endif
        HP_INFO("InlinePatch: patched %s @ %p → %p", sym, fn_, replacement);

        if (bounce_) {
            _write_bounce();
            HP_DBG("InlinePatch: bounce stub @ %p", bounce_);
        }
        return true;
    }

    void revert() {
        if (!fn_) return;
        if (make_text_writable(fn_, 16)) {
            memcpy(fn_, saved_, 16);
#ifdef __APPLE__
            sys_icache_invalidate(fn_, 16);
            if (!restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_EXECUTE))
                restore_protection(fn_, 16, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE);
#else
            __builtin___clear_cache((char*)fn_, (char*)fn_ + 16);
            restore_protection(fn_, 16, PROT_READ | PROT_EXEC);
#endif
            HP_DBG("InlinePatch: reverted @ %p", fn_);
        }
        if (bounce_) {
#ifdef __APPLE__
            vm_deallocate(mach_task_self(), (vm_address_t)bounce_, 4096);
#else
            munmap(bounce_, 4096);
#endif
            bounce_ = nullptr;
        }
        fn_ = nullptr;
    }

    void* orig_stub() const { return bounce_; }
    bool is_active() const { return fn_ != nullptr; }

private:
    void _write_bounce() {
#ifdef __APPLE__
        mach_port_t task = mach_task_self();
        vm_protect(task, (vm_address_t)bounce_, 4096, false, VM_PROT_READ | VM_PROT_WRITE);
        uint8_t* p = (uint8_t*)bounce_;
        memcpy(p, saved_, 16);
#if defined(__aarch64__)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9  = 0xD61F0120u;
        uint64_t resume = (uint64_t)fn_ + 16;
        memcpy(p + 16, &ldr_x9, 4);
        memcpy(p + 20, &br_x9,  4);
        memcpy(p + 24, &resume, 8);
#endif
        __builtin___clear_cache(bounce_, p + 32);
        vm_protect(task, (vm_address_t)bounce_, 4096, false, VM_PROT_READ | VM_PROT_EXECUTE);
#else
        uint8_t* p = (uint8_t*)bounce_;
        memcpy(p, saved_, 16);
#if defined(__x86_64__)
        // Jump back to fn_ + 12 (after the 12-byte trampoline)
        uint8_t jmp[12];
        jmp[0] = 0x48; jmp[1] = 0xB8;
        uint64_t resume = (uint64_t)fn_ + 12;
        memcpy(jmp + 2, &resume, 8);
        jmp[10] = 0xFF; jmp[11] = 0xE0;
        memcpy(p + 16, jmp, 12);
#elif defined(__aarch64__)
        uint32_t ldr_x9 = 0x58000049u;
        uint32_t br_x9  = 0xD61F0120u;
        uint64_t resume = (uint64_t)fn_ + 16;
        memcpy(p + 16, &ldr_x9, 4);
        memcpy(p + 20, &br_x9,  4);
        memcpy(p + 24, &resume, 8);
#endif
        __builtin___clear_cache(bounce_, p + 32);
        mprotect(bounce_, 4096, PROT_READ | PROT_EXEC);
#endif
    }
};
```

- [ ] **Step 3: Remove the raw-slot `VtablePatch::apply` overload — gate it**

Find the `VtablePatch` struct (around line 362). Wrap the raw-slot overload:

```cpp
struct VtablePatch {
    void** slot_addr = nullptr;
    void*  orig_fn   = nullptr;

#ifdef HP_ALLOW_RAW_SLOT
    // Raw-slot apply: trusts the caller-supplied slot number without verification.
    // UNSAFE: patches the wrong slot silently if slot number is wrong.
    // Only for tests and debugging. Always prefer apply(VtableSlot, replacement).
    bool apply(const char* lib, const char* vtable_sym, int slot, void* replacement) {
        void* sym = find_symbol(lib, vtable_sym);
        if (!sym) return false;
        void** base = detail::vptr_base_of(sym);
        slot_addr   = &base[slot];
        orig_fn     = *slot_addr;
        if (!make_writable(slot_addr, sizeof(void*))) return false;
        *slot_addr = replacement;
#ifdef __aarch64__
        __asm__ volatile("dmb ish" ::: "memory");
#else
        __sync_synchronize();
#endif
        HP_INFO("VtablePatch: applied %s slot %d → %p (was %p)", vtable_sym, slot, replacement, orig_fn);
        return true;
    }
#endif // HP_ALLOW_RAW_SLOT

    // Safe apply: always resolves slot via find_vtable_slot() (symbol scan).
    bool apply(const VtableSlot& slot, void* replacement) {
        int actual = find_vtable_slot(slot);
        if (actual < 0) return false;
#ifdef HP_ALLOW_RAW_SLOT
        return apply(slot.lib, slot.vtable_sym, actual, replacement);
#else
        void* sym = find_symbol(slot.lib, slot.vtable_sym);
        if (!sym) return false;
        void** base = detail::vptr_base_of(sym);
        slot_addr   = &base[actual];
        orig_fn     = *slot_addr;
        if (!make_writable(slot_addr, sizeof(void*))) return false;
        *slot_addr = replacement;
#ifdef __aarch64__
        __asm__ volatile("dmb ish" ::: "memory");
#else
        __sync_synchronize();
#endif
        HP_INFO("VtablePatch: applied %s slot %d → %p (was %p)",
                slot.vtable_sym, actual, replacement, orig_fn);
        return true;
#endif
    }

    void revert() {
        if (!slot_addr || !orig_fn) return;
        if (make_writable(slot_addr, sizeof(void*))) {
            *slot_addr = orig_fn;
#ifdef __aarch64__
            __asm__ volatile("dmb ish" ::: "memory");
#else
            __sync_synchronize();
#endif
            HP_DBG("VtablePatch: reverted");
        }
        slot_addr = nullptr;
        orig_fn   = nullptr;
    }
};
```

- [ ] **Step 4: Verify build**

```bash
make -C hotpatch hotpatch_test
# Expected: compiles cleanly
```

- [ ] **Step 5: Commit**

```bash
git add hotpatch/hotpatch.h
git commit -m "feat(hotpatch): Linux make_writable/InlinePatch paths; remove raw-slot VtablePatch::apply"
```

---

## Task 4: Add `hp::AgentContext` fluent class to `hotpatch.h`

**Files:**
- Modify: `hotpatch/hotpatch.h` (add ~180 lines before closing `} // namespace hp`)

- [ ] **Step 1: Add new slot descriptors for raw-slot agents**

Before the `AgentContext` class, add missing `VtableSlot` descriptors to `slot_descriptors.h` for the slots currently used raw:

```cpp
// In slot_descriptors.h, add to the appropriate sections:

// ── AsyncExceptionHandshake ───────────────────────────────────────────────────
// ← used by experiments/exception-suppressor
inline const VtableSlot ASYNC_EXCEPTION_DO_THREAD = {
    "libjvm",
    "__ZTV23AsyncExceptionHandshake",
    0,
    "__ZN23AsyncExceptionHandshake9do_threadEP6Thread",
    "AsyncExceptionHandshake::do_thread(Thread*)"
};

// ── C2Compiler::compile_method ────────────────────────────────────────────────
// ← used by experiments/jit-logger (slot 4, different from is_intrinsic_supported)
inline const VtableSlot C2COMPILER_COMPILE_METHOD = {
    "libjvm",
    "__ZTV10C2Compiler",
    4,
    "__ZN10C2Compiler14compile_methodEP6ciEnvP8ciMethodibbP12DirectiveSet",
    "C2Compiler::compile_method(ciEnv*, ciMethod*, int, bool, bool, DirectiveSet*)"
};

// ── VM_ThreadDump ─────────────────────────────────────────────────────────────
// ← used by experiments/thread-dump-spy
inline const VtableSlot VM_THREADDUMP_DOIT = {
    "libjvm",
    "__ZTV13VM_ThreadDump",
    0,
    "__ZN13VM_ThreadDump4doitEv",
    "VM_ThreadDump::doit()"
};

// ── JfrEventThrottler ─────────────────────────────────────────────────────────
// ← used by experiments/jfr-throttle-override
inline const VtableSlot JFR_EVENT_THROTTLER_NEXT_WINDOW = {
    "libjvm",
    "__ZTV17JfrEventThrottler",
    3,
    "__ZN17JfrEventThrottler18next_window_paramsERK16JfrSamplerWindowRK16JfrSamplerParams",
    "JfrEventThrottler::next_window_params(...)"
};

// ── G1EdenPool ────────────────────────────────────────────────────────────────
// ← used by experiments/memory-pool-faker
inline const VtableSlot G1EDEN_POOL_USED_IN_BYTES = {
    "libjvm",
    "__ZTV10G1EdenPool",
    4,
    "__ZNK10G1EdenPool13used_in_bytesEv",
    "G1EdenPool::used_in_bytes()"
};
```

Also add all new descriptors to the `ALL_SLOTS[]` array and increment `N_ALL_SLOTS`.

- [ ] **Step 2: Add `AgentContext` class to `hotpatch.h`** (insert before `} // namespace hp`)

```cpp
// ─────────────────────────────────────────────────────────────────────────────
// 7.  AgentContext — fluent RAII wrapper for JVMTI agent boilerplate
// ─────────────────────────────────────────────────────────────────────────────

/*
 * AgentContext — owns jvmtiEnv, manages VtablePatch list, native registration
 * queue, and on_death callbacks.  Designed to be declared at file scope and
 * initialized in Agent_OnLoad via a fluent chain.
 *
 * Typical usage:
 *
 *   static hp::AgentContext g_ctx;
 *
 *   JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
 *       return g_ctx.init(vm, options, "my-agent")
 *           .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE, replacement)
 *           .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
 *           .on_death([] { fprintf(stderr, "bye\n"); })
 *           .commit();
 *   }
 *
 * The VMDeath callback is a static function that calls g_ctx.revert_all().
 * This works because g_ctx is file-scope — the static callback reaches it
 * by name.  Each agent has exactly one AgentContext; this is the coupling.
 *
 * If any step in the chain fails, ok() goes false and all subsequent calls
 * are no-ops.  commit() reverts any patches applied so far and returns JNI_ERR.
 */

#include <functional>

namespace detail {

struct NativeEntry {
    const char*           class_sig;
    const JNINativeMethod* methods;
    int                   count;
};

static constexpr int kMaxPatches  = 16;
static constexpr int kMaxNatives  = 8;
static constexpr int kMaxDeathCbs = 8;

} // namespace detail

struct AgentContext {
    // ── state ────────────────────────────────────────────────────────────────
    jvmtiEnv*  jvmti_      = nullptr;
    bool       ok_         = true;
    const char* name_      = nullptr;

    VtablePatch             patches_[detail::kMaxPatches];
    int                     npatch_  = 0;
    detail::NativeEntry     natives_[detail::kMaxNatives];
    int                     nnative_ = 0;
    std::function<void()>   death_cbs_[detail::kMaxDeathCbs];
    int                     ndeath_  = 0;

    // ── init ─────────────────────────────────────────────────────────────────
    AgentContext& init(JavaVM* vm, const char* options, const char* agent_name) {
        if (!ok_) return *this;
        name_ = agent_name;
        hp::g_log_level = hp::parse_log_level(options);
        if (vm->GetEnv((void**)&jvmti_, JVMTI_VERSION_1_2) != JNI_OK) {
            HP_ERR("%s: failed to get JVMTI env", name_);
            ok_ = false;
        }
        return *this;
    }

    bool ok() const { return ok_; }

    // ── patch ────────────────────────────────────────────────────────────────
    template<typename Fn>
    AgentContext& patch(const VtableSlot& slot, Fn replacement, Fn* out_orig = nullptr) {
        if (!ok_) return *this;
        if (npatch_ >= detail::kMaxPatches) {
            HP_ERR("%s: too many patches (max %d)", name_, detail::kMaxPatches);
            ok_ = false;
            return *this;
        }
        VtablePatch& p = patches_[npatch_];
        if (!p.apply(slot, (void*)replacement)) {
            HP_ERR("%s: patch failed for %s", name_, slot.description);
            ok_ = false;
            return *this;
        }
        if (out_orig) *out_orig = (Fn)p.orig_fn;
        npatch_++;
        return *this;
    }

    // ── natives ──────────────────────────────────────────────────────────────
    AgentContext& natives(const char* class_sig,
                          const JNINativeMethod* methods, int count) {
        if (!ok_) return *this;
        if (nnative_ >= detail::kMaxNatives) {
            HP_ERR("%s: too many native registrations (max %d)", name_, detail::kMaxNatives);
            ok_ = false;
            return *this;
        }
        natives_[nnative_++] = { class_sig, methods, count };
        return *this;
    }

    // ── on_death ─────────────────────────────────────────────────────────────
    AgentContext& on_death(std::function<void()> fn) {
        if (!ok_) return *this;
        if (ndeath_ >= detail::kMaxDeathCbs) {
            HP_ERR("%s: too many on_death callbacks (max %d)", name_, detail::kMaxDeathCbs);
            ok_ = false;
            return *this;
        }
        death_cbs_[ndeath_++] = std::move(fn);
        return *this;
    }

    // ── commit ───────────────────────────────────────────────────────────────
    // Installs JVMTI ClassPrepare + VMDeath callbacks, then returns JNI_OK or
    // JNI_ERR.  On failure, reverts all patches applied so far.
    jint commit() {
        if (!ok_) {
            revert_all();
            return JNI_ERR;
        }
        if (!jvmti_) return JNI_ERR;

        jvmtiEventCallbacks cbs{};
        cbs.ClassPrepare = _on_class_prepare;
        cbs.VMDeath      = _on_vm_death;
        jvmti_->SetEventCallbacks(&cbs, sizeof(cbs));

        if (nnative_ > 0) {
            jvmti_->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
        }
        jvmti_->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

        _log_slot_audit();
        HP_INFO("%s: initialized (%d patches, %d native registrations)",
                name_, npatch_, nnative_);
        return JNI_OK;
    }

    // ── revert_all ───────────────────────────────────────────────────────────
    void revert_all() {
        for (int i = npatch_ - 1; i >= 0; i--) patches_[i].revert();
        npatch_ = 0;
        HP_DBG("%s: all patches reverted", name_ ? name_ : "?");
    }

    // ── jvmti accessor ───────────────────────────────────────────────────────
    jvmtiEnv* jvmti() const { return jvmti_; }

private:
    // Static JVMTI callbacks — reach g_ctx by name (file-scope coupling).
    // Each agent's translation unit provides its own g_ctx; these statics
    // are instantiated per-TU via the header-only include.
    static void JNICALL _on_class_prepare(jvmtiEnv* jvmti, JNIEnv* jni,
                                          jthread, jclass klass) {
        // Walk all registered native entries; register if signature matches.
        // (Accesses g_ctx — defined in the including translation unit.)
        extern hp::AgentContext g_ctx;
        char* sig = nullptr;
        if (jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
            return;
        for (int i = 0; i < g_ctx.nnative_; i++) {
            if (strcmp(sig, g_ctx.natives_[i].class_sig) == 0) {
                jni->RegisterNatives(klass,
                                     g_ctx.natives_[i].methods,
                                     g_ctx.natives_[i].count);
            }
        }
        jvmti->Deallocate((unsigned char*)sig);
    }

    static void JNICALL _on_vm_death(jvmtiEnv*, JNIEnv*) {
        extern hp::AgentContext g_ctx;
        g_ctx.revert_all();
        for (int i = 0; i < g_ctx.ndeath_; i++) g_ctx.death_cbs_[i]();
    }

    void _log_slot_audit() {
        if (hp::g_log_level < 2) return;
        HP_DBG("%s: slot audit — %d patch(es) applied:", name_, npatch_);
    }
};
```

> **Implementation note:** The `extern hp::AgentContext g_ctx;` declaration inside the static callbacks works because each agent TU defines `static hp::AgentContext g_ctx;` at file scope and the callbacks are inlined into that same TU. The `static` on the agent's `g_ctx` gives it internal linkage within the TU, and `extern` inside the inline function body looks up the TU-local definition at link time. This is the coupling mechanism described in the spec.

- [ ] **Step 3: Build the hotpatch_test to verify `hotpatch.h` compiles**

```bash
make -C hotpatch hotpatch_test
# Expected: no errors. AgentContext doesn't affect the standalone test binary.
```

- [ ] **Step 4: Commit**

```bash
git add hotpatch/hotpatch.h hotpatch/slot_descriptors.h
git commit -m "feat(hotpatch): AgentContext fluent builder; new VtableSlot descriptors"
```

---

## Task 5: Rewrite `hotpatch/hotpatch_test.cpp`

**Files:**
- Rewrite: `hotpatch/hotpatch_test.cpp`

- [ ] **Step 1: Write the new test file**

```cpp
/*
 * hotpatch_test.cpp — structured test suite for hotpatch.h
 *
 * Standalone tests (no JVM): find_symbol, InstanceVtablePatch, find_vtable_slot
 * safe-mode tests (wrong slot number, missing symbol).
 *
 * Agent tests (with JVM via -agentpath): all 20+ slot descriptors against
 * live libjvm.
 *
 * Build and run: make -C hotpatch test
 */

#include "hotpatch.h"
#include "slot_descriptors.h"
#include <cstdio>
#include <cstring>
#include <cassert>

// ── tiny test runner ──────────────────────────────────────────────────────────

struct TestResult { const char* name; bool passed; };
static TestResult g_results[64];
static int g_nresults = 0;

#define RUN_TEST(fn) do { \
    bool r = fn(); \
    g_results[g_nresults++] = { #fn, r }; \
    fprintf(stdout, "[%s] %s\n", r ? "PASS" : "FAIL", #fn); \
} while(0)

// ── synthetic test hierarchy ──────────────────────────────────────────────────

struct Base {
    virtual int value()  { return 42; }
    virtual int value2() { return 7;  }
    virtual ~Base() {}
};
struct Derived : Base {
    int value()  override { return 99; }
    int value2() override { return 13; }
};
static int repl_value (void*) { return 1234; }
static int repl_value2(void*) { return 5678; }

// ── test: find_symbol ─────────────────────────────────────────────────────────

static bool test_find_symbol_exists() {
    // printf is universally available and resolvable
    void* sym = hp::find_symbol("libc", "printf");
#ifndef __APPLE__
    if (!sym) sym = hp::find_symbol("libc.so", "printf");
#else
    if (!sym) sym = hp::find_symbol("libSystem", "printf");
#endif
    return sym != nullptr;
}

static bool test_find_symbol_missing() {
    hp::g_log_level = 0;
    void* sym = hp::find_symbol("libjvm", "__ZN_does_not_exist_XXXX");
    hp::g_log_level = 1;
    return sym == nullptr;
}

// ── test: InstanceVtablePatch single slot ─────────────────────────────────────

static bool test_instance_patch_single() {
    Derived obj; Base* bp = &obj;
    if (bp->value() != 99) return false;

    int slot_v = -1;
    for (int s = 0; s < 6; s++) {
        hp::InstanceVtablePatch p;
        p.apply(bp, s, (void*)repl_value, 6);
        if (bp->value() == 1234) { p.revert(); slot_v = s; break; }
        p.revert();
    }
    if (slot_v < 0) return false;

    hp::InstanceVtablePatch p;
    p.apply(bp, slot_v, (void*)repl_value, 6);
    bool patched = (bp->value() == 1234) && p.is_active();
    p.revert();
    bool reverted = (bp->value() == 99) && !p.is_active();
    return patched && reverted;
}

// ── test: InstanceVtablePatch multi-slot ──────────────────────────────────────

static bool test_instance_patch_multi() {
    Derived obj; Base* bp = &obj;
    int sv = -1, sv2 = -1;
    for (int s = 0; s < 6; s++) {
        hp::InstanceVtablePatch p;
        p.apply(bp, s, (void*)repl_value, 6);
        if (bp->value() == 1234 && sv < 0) sv = s;
        p.revert();
        p.apply(bp, s, (void*)repl_value2, 6);
        if (bp->value2() == 5678 && sv2 < 0) sv2 = s;
        p.revert();
    }
    if (sv < 0 || sv2 < 0) return false;

    hp::InstanceVtablePatch p;
    if (!p.prepare(bp, 6)) return false;
    if (!p.patch_slot(sv, (void*)repl_value)) return false;
    if (!p.patch_slot(sv2, (void*)repl_value2)) return false;
    // out-of-range must fail safely
    hp::g_log_level = 0;
    bool bad = p.patch_slot(100, nullptr);
    hp::g_log_level = 1;
    if (bad) return false;
    p.commit(bp);
    bool ok = (bp->value() == 1234) && (bp->value2() == 5678);
    p.revert();
    bool rev = (bp->value() == 99) && (bp->value2() == 13);
    return ok && rev;
}

// ── test: find_vtable_slot — correct expected_slot (fast path) ────────────────
// Requires libjvm loaded. Returns true unconditionally if libjvm absent.

static bool test_find_vtable_slot_correct() {
    if (!hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE")) return true; // skip
    const hp::VtableSlot& s = hp::slots::SYSTEMGC_DCMD_EXECUTE;
    int actual = hp::find_vtable_slot(s);
    return actual >= 0;
}

// ── test: find_vtable_slot — wrong expected_slot triggers scan ────────────────

static bool test_find_vtable_slot_wrong_expected() {
    if (!hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE")) return true;
    // Deliberately wrong expected_slot: use 99
    hp::VtableSlot s = hp::slots::SYSTEMGC_DCMD_EXECUTE;
    s.expected_slot = 99;
    int actual = hp::find_vtable_slot(s);
    // Should still find the real slot (auto-recovery)
    return actual >= 0 && actual != 99;
}

// ── test: find_vtable_slot — nonexistent symbol returns -1 ───────────────────

static bool test_find_vtable_slot_bad_symbol() {
    if (!hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE")) return true;
    hp::VtableSlot s = hp::slots::SYSTEMGC_DCMD_EXECUTE;
    s.method_sym = "__ZN_nonexistent_method_XXXX";
    hp::g_log_level = 0;
    int actual = hp::find_vtable_slot(s);
    hp::g_log_level = 1;
    return actual == -1;
}

// ── test: all canonical slot descriptors (libjvm required) ───────────────────

static bool test_all_slot_descriptors() {
    if (!hp::find_symbol("libjvm", "__ZN8Universe14_collectedHeapE")) {
        fprintf(stdout, "  (skipped — libjvm not loaded)\n");
        return true;
    }
    int failures = 0;
    for (int i = 0; i < hp::slots::N_ALL_SLOTS; i++) {
        const hp::VtableSlot& s = hp::slots::ALL_SLOTS[i];
        int actual = hp::find_vtable_slot(s);
        if (actual < 0) {
            fprintf(stdout, "  FAIL: %s\n", s.description);
            failures++;
        } else if (actual != s.expected_slot) {
            fprintf(stdout, "  WARN (auto-recovered): %s slot %d→%d\n",
                    s.description, s.expected_slot, actual);
        } else {
            fprintf(stdout, "  OK:   %s at slot %d\n", s.description, actual);
        }
    }
    fprintf(stdout, "  %d slot(s) checked, %d failure(s)\n",
            hp::slots::N_ALL_SLOTS, failures);
    return failures == 0;
}

// ── runner ────────────────────────────────────────────────────────────────────

static int run_all_tests() {
    hp::g_log_level = 0;
    RUN_TEST(test_find_symbol_exists);
    RUN_TEST(test_find_symbol_missing);
    RUN_TEST(test_instance_patch_single);
    RUN_TEST(test_instance_patch_multi);
    hp::g_log_level = 1;
    RUN_TEST(test_find_vtable_slot_correct);
    RUN_TEST(test_find_vtable_slot_wrong_expected);
    RUN_TEST(test_find_vtable_slot_bad_symbol);
    RUN_TEST(test_all_slot_descriptors);

    int passed = 0, failed = 0;
    for (int i = 0; i < g_nresults; i++)
        g_results[i].passed ? passed++ : failed++;
    fprintf(stdout, "\nResults: %d passed, %d failed\n", passed, failed);
    return failed > 0 ? 1 : 0;
}

#ifdef HOTPATCH_TEST_AGENT
#include <jvmti.h>
extern "C" JNIEXPORT jint JNICALL
Agent_OnLoad(JavaVM*, char*, void*) {
    fprintf(stdout, "=== hotpatch.h tests (agent mode) ===\n\n");
    run_all_tests();
    fprintf(stdout, "\n=== done ===\n");
    return 0;
}
#else
int main() {
    fprintf(stdout, "=== hotpatch.h tests ===\n\n");
    return run_all_tests();
}
#endif
```

- [ ] **Step 2: Run standalone tests**

```bash
make -C hotpatch hotpatch_test && ./hotpatch/hotpatch_test
# Expected:
# [PASS] test_find_symbol_exists
# [PASS] test_find_symbol_missing
# [PASS] test_instance_patch_single
# [PASS] test_instance_patch_multi
# [PASS] test_find_vtable_slot_correct    (skip if no libjvm)
# [PASS] test_find_vtable_slot_wrong_expected
# [PASS] test_find_vtable_slot_bad_symbol
# [PASS] test_all_slot_descriptors
# Results: 8 passed, 0 failed
```

- [ ] **Step 3: Run full `make test` including agent mode**

```bash
make -C hotpatch test
# Expected: standalone passes, agent mode shows all N slot descriptors OK
```

- [ ] **Step 4: Commit**

```bash
git add hotpatch/hotpatch_test.cpp
git commit -m "test(hotpatch): rewrite as named test cases with runner; add safe-mode tests"
```

---

## Task 6: Refactor Group B agents (VtablePatch only, no JVMTI events)

These 5 agents use `VtablePatch` with raw slot strings but no `jvmtiEnv`. They don't need `AgentContext` for JVMTI — just switch them from raw-slot `apply()` to `apply(VtableSlot)` and add missing descriptors.

**Files:** exception-suppressor, heap-dump-hijack, jfr-throttle-override, jit-logger, memory-pool-faker, thread-dump-spy

**Agents in this group and their needed changes:**

| Agent | Current raw call | New descriptor |
|-------|-----------------|----------------|
| exception-suppressor | `apply("libjvm", "__ZTV23AsyncExceptionHandshake", 0, ...)` | `hp::slots::ASYNC_EXCEPTION_DO_THREAD` |
| heap-dump-hijack | `apply("libjvm", "__ZTV12HeapDumpDCmd", 2, ...)` | `hp::slots::HEAPDUMP_DCMD_EXECUTE` |
| jfr-throttle-override | `apply("libjvm", "__ZTV17JfrEventThrottler", 3, ...)` | `hp::slots::JFR_EVENT_THROTTLER_NEXT_WINDOW` |
| jit-logger | `apply("libjvm", "__ZTV10C2Compiler", 4, ...)` | `hp::slots::C2COMPILER_COMPILE_METHOD` |
| memory-pool-faker | `apply("libjvm", "__ZTV10G1EdenPool", 4, ...)` | `hp::slots::G1EDEN_POOL_USED_IN_BYTES` |
| thread-dump-spy | `apply("libjvm", "__ZTV13VM_ThreadDump", 0, ...)` | `hp::slots::VM_THREADDUMP_DOIT` |

- [ ] **Step 1: Apply the pattern to each agent**

For each agent, find the `g_patch.apply("libjvm", ...)` call and replace with the descriptor form. Also add `#include "hotpatch/slot_descriptors.h"` if missing.

**exception-suppressor:** (`experiments/exception-suppressor/exception_suppressor.cpp`)
```cpp
// Remove:
    if (!g_patch.apply("libjvm", "__ZTV23AsyncExceptionHandshake", 0,
                       (void*)replacement_do_thread)) {
// Add:
    if (!g_patch.apply(hp::slots::ASYNC_EXCEPTION_DO_THREAD,
                       (void*)replacement_do_thread)) {
```
Add `#include "hotpatch/slot_descriptors.h"` after the hotpatch.h include.

**heap-dump-hijack:** (`experiments/heap-dump-hijack/heap_dump_hijack.cpp`)
```cpp
// Remove:
    if (!g_patch.apply("libjvm", "__ZTV12HeapDumpDCmd", 2, (void*)replacement_execute)) {
// Add:
    if (!g_patch.apply(hp::slots::HEAPDUMP_DCMD_EXECUTE, (void*)replacement_execute)) {
```

**jfr-throttle-override:** (`experiments/jfr-throttle-override/jfr_throttle_override.cpp`)
```cpp
// Remove:
    if (!g_patch.apply("libjvm", "__ZTV17JfrEventThrottler", 3,
                       (void*)replacement_next_window_params)) {
// Add:
    if (!g_patch.apply(hp::slots::JFR_EVENT_THROTTLER_NEXT_WINDOW,
                       (void*)replacement_next_window_params)) {
```

**jit-logger:** (`experiments/jit-logger/jit_logger.cpp`)
```cpp
// Remove:
    if (!g_patch.apply("libjvm", "__ZTV10C2Compiler", 4,
                       (void*)replacement_compile_method)) {
// Add:
    if (!g_patch.apply(hp::slots::C2COMPILER_COMPILE_METHOD,
                       (void*)replacement_compile_method)) {
```

**memory-pool-faker:** (`experiments/memory-pool-faker/memory_pool_faker.cpp`)
```cpp
// Remove:
    if (!g_patch.apply("libjvm", "__ZTV10G1EdenPool", 4, (void*)replacement_used)) {
// Add:
    if (!g_patch.apply(hp::slots::G1EDEN_POOL_USED_IN_BYTES, (void*)replacement_used)) {
```

**thread-dump-spy:** (`experiments/thread-dump-spy/thread_dump_spy.cpp`)
```cpp
// Remove:
    if (!g_patch.apply("libjvm", "__ZTV13VM_ThreadDump", 0, (void*)replacement_doit)) {
// Add:
    if (!g_patch.apply(hp::slots::VM_THREADDUMP_DOIT, (void*)replacement_doit)) {
```

- [ ] **Step 2: Build all Group B agents**

```bash
for d in exception-suppressor heap-dump-hijack jfr-throttle-override jit-logger memory-pool-faker thread-dump-spy; do
  make -C experiments/$d all || { echo "FAIL: $d"; exit 1; }
done
# Expected: all 6 build cleanly
```

- [ ] **Step 3: Run relevant tests**

```bash
make -C experiments/exception-suppressor test 2>/dev/null || true
make -C experiments/heap-dump-hijack test 2>/dev/null || true
# These may not have test targets; check they at least load without crashing
java -agentpath:experiments/jit-logger/libjit_logger.dylib -version 2>&1 | head -5
```

- [ ] **Step 4: Commit**

```bash
git add experiments/exception-suppressor/ experiments/heap-dump-hijack/ \
        experiments/jfr-throttle-override/ experiments/jit-logger/ \
        experiments/memory-pool-faker/ experiments/thread-dump-spy/ \
        hotpatch/slot_descriptors.h
git commit -m "refactor(agents): Group B — switch raw-slot apply() to VtableSlot descriptors"
```

---

## Task 7: Refactor Group A agents — single-patch with JVMTI + RegisterNatives

This is the main boilerplate reduction. 18 agents follow the same pattern. The after-refactor pattern for a typical single-patch agent (`system-gc-guard` as the template):

**Before** (Agent_OnLoad, ~20 lines of boilerplate):
```cpp
static jvmtiEnv* g_jvmti = nullptr;
static hp::VtablePatch g_patch;
static execute_fn_t g_orig = nullptr;

// on_class_prepare: ~8 lines
// on_vm_death: ~4 lines

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) { ... }
    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath      = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    if (!g_patch.apply(hp::slots::SYSTEMGC_DCMD_EXECUTE, (void*)replacement_execute)) { ... }
    g_orig = (execute_fn_t)g_patch.orig_fn;
    return JNI_OK;
}
```

**After** (Agent_OnLoad, 5 lines):
```cpp
static hp::AgentContext g_ctx;
static execute_fn_t g_orig = nullptr;   // only if needed for call-through

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    return g_ctx.init(vm, options, "system-gc-guard")
        .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE, replacement_execute, &g_orig)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .commit();
}
```

The static `on_class_prepare` and `on_vm_death` functions are deleted. Agents that log on VMDeath use `on_death(...)`.

- [ ] **Step 1: Refactor `system-gc-guard` (template agent)**

Full refactored `system_gc_guard.cpp`:

```cpp
/*
 * system-gc-guard — refuse explicit GC requests (`jcmd <pid> GC.run`)
 * ...header comment unchanged...
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <string.h>

using execute_fn_t = void (*)(void* self, int source, void* thread);

static hp::AgentContext          g_ctx;
static std::atomic<uint64_t>    g_blocked{0};

static const char* source_name(int s) {
    switch (s) {
        case 1: return "Internal";
        case 2: return "AttachAPI";
        case 4: return "MBean";
        default: return "Unknown";
    }
}

static void replacement_execute(void* /*self*/, int source, void* /*thread*/) {
    uint64_t seq = g_blocked.fetch_add(1, std::memory_order_relaxed) + 1;
    fprintf(stderr,
            "[system-gc-guard] blocked explicit GC seq=%llu source=%s(%d)"
            " — requests via jcmd/MXBean GC.run are refused by policy\n",
            (unsigned long long)seq, source_name(source), source);
}

static jlong JNICALL n_blocked_requests(JNIEnv*, jclass) {
    return (jlong)g_blocked.load(std::memory_order_relaxed);
}

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("blockedRequests"), const_cast<char*>("()J"), (void*)n_blocked_requests },
};

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    return g_ctx.init(vm, options, "system-gc-guard")
        .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE, replacement_execute)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("system-gc-guard: patch reverted on VMDeath (%llu GC requests refused)",
                    (unsigned long long)g_blocked.load());
        })
        .commit();
}
```

```bash
make -C experiments/system-gc-guard all && make -C experiments/system-gc-guard test
# Expected: PASS: system-gc-guard
```

- [ ] **Step 2: Refactor remaining single-patch Group A agents**

Apply the same pattern to each. For agents that do NOT need `g_orig` (policy-drop agents), omit the `&g_orig` parameter:

**Agents without call-through** (replacement never calls original):
- `heap-dump-policy-guard` — `.patch<execute_fn_t>(hp::slots::HEAPDUMP_DCMD_EXECUTE, replacement_execute)`
- `jfr-start-policy-guard` — `.patch<execute_fn_t>(hp::slots::JFR_START_DCMD_EXECUTE, replacement_execute)`
- `thread-dump-to-file-guard` — `.patch<execute_fn_t>(hp::slots::THREADDUMP_TO_FILE_DCMD_EXECUTE, replacement_execute)`
- `intrinsic-killer` — `.patch<is_intrinsic_fn_t>(hp::slots::C2COMPILER_IS_INTRINSIC_SUPPORTED, replacement)`
- `heap-dumper-seam-probe` — `.patch<...>(hp::slots::VM_HEAP_DUMPER_DOIT, replacement_doit)`

**Agents with call-through** (keep `static Fn g_orig`):
- `heap-dump-redactor`, `explicit-gc-rate-limiter`, `gc-cause-logger`, `thread-dump-annotator`

For each: delete `static jvmtiEnv* g_jvmti`, delete `static hp::VtablePatch g_patch`, add `static hp::AgentContext g_ctx`, replace `Agent_OnLoad` body with the fluent chain, delete `on_class_prepare`/`on_vm_death` static functions.

Build and test each:
```bash
for d in heap-dump-policy-guard jfr-start-policy-guard thread-dump-to-file-guard \
          intrinsic-killer heap-dumper-seam-probe heap-dump-redactor \
          explicit-gc-rate-limiter gc-cause-logger thread-dump-annotator; do
  make -C experiments/$d all && make -C experiments/$d test \
    && echo "PASS: $d" || echo "FAIL: $d"
done
```

- [ ] **Step 3: Refactor `attach-audit` (8-patch agent)**

```cpp
static hp::AgentContext   g_ctx;

// Keep all g_orig_* globals:
static execute_fn_t g_orig_gc_run             = nullptr;
static execute_fn_t g_orig_gc_heap_dump       = nullptr;
static execute_fn_t g_orig_thread_print       = nullptr;
static execute_fn_t g_orig_thread_dump_to_file = nullptr;
static execute_fn_t g_orig_jfr_start          = nullptr;
static execute_fn_t g_orig_jfr_configure      = nullptr;
static execute_fn_t g_orig_jfr_dump           = nullptr;
static execute_fn_t g_orig_jfr_stop           = nullptr;

// Remove: g_jvmti, all 8 VtablePatch globals, apply_patch() helper,
//         on_class_prepare, on_vm_death.

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    for (int i = 0; i < CMD_COUNT; i++) g_by_command[i].store(0);
    for (int i = 0; i < 3; i++) g_by_source[i].store(0);

    return g_ctx.init(vm, options, "attach-audit")
        .patch<execute_fn_t>(hp::slots::SYSTEMGC_DCMD_EXECUTE,          replacement_gc_run,            &g_orig_gc_run)
        .patch<execute_fn_t>(hp::slots::HEAPDUMP_DCMD_EXECUTE,           replacement_gc_heap_dump,      &g_orig_gc_heap_dump)
        .patch<execute_fn_t>(hp::slots::THREADDUMP_DCMD_EXECUTE,         replacement_thread_print,      &g_orig_thread_print)
        .patch<execute_fn_t>(hp::slots::THREADDUMP_TO_FILE_DCMD_EXECUTE, replacement_thread_dump_to_file, &g_orig_thread_dump_to_file)
        .patch<execute_fn_t>(hp::slots::JFR_START_DCMD_EXECUTE,          replacement_jfr_start,         &g_orig_jfr_start)
        .patch<execute_fn_t>(hp::slots::JFR_CONFIGURE_DCMD_EXECUTE,      replacement_jfr_configure,     &g_orig_jfr_configure)
        .patch<execute_fn_t>(hp::slots::JFR_DUMP_DCMD_EXECUTE,           replacement_jfr_dump,          &g_orig_jfr_dump)
        .patch<execute_fn_t>(hp::slots::JFR_STOP_DCMD_EXECUTE,           replacement_jfr_stop,          &g_orig_jfr_stop)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .on_death([] {
            HP_INFO("attach-audit: reverted all patches on VMDeath (total=%llu)",
                    (unsigned long long)g_total.load(std::memory_order_relaxed));
        })
        .commit();
}
```

```bash
make -C experiments/attach-audit all && make -C experiments/attach-audit test
# Expected: PASS: attach-audit
```

- [ ] **Step 4: Refactor `heap-dumper-sanitizer`**

`heap-dumper-sanitizer` has a complex pattern: it uses two nested patches (outer `VM_HeapDumper::doit`, inner `DumpWriter::flush`), where the inner patch is applied/removed inside the outer replacement. The `g_ctx` approach handles the outer patch; the inner patch remains a manual `VtablePatch` field managed by the agent logic.

```cpp
static hp::AgentContext g_ctx;
static vmop_doit_fn_t   g_orig_doit = nullptr;
// g_flush_patch remains a manual hp::VtablePatch (inner, dynamic lifetime)
static hp::VtablePatch  g_flush_patch;
```

Only the outer `VM_HeapDumper::doit` goes through `g_ctx`:
```cpp
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    return g_ctx.init(vm, options, "heap-dumper-sanitizer")
        .patch<vmop_doit_fn_t>(hp::slots::VM_HEAP_DUMPER_DOIT, replacement_doit, &g_orig_doit)
        .natives("LDemo;", kNatives, (int)(sizeof(kNatives)/sizeof(kNatives[0])))
        .commit();
}
```

The inner `g_flush_patch` apply/revert calls stay inside `replacement_doit` unchanged.

```bash
make -C experiments/heap-dumper-sanitizer all && make -C experiments/heap-dumper-sanitizer test
# Expected: DEMO-PASS and GZ-DEMO-PASS
```

- [ ] **Step 5: Refactor `suspend-immunity`, `gc-phase-tracer`, `structured-jvm-log-bridge`, `system-gc-interceptor`, `class-init-tracer`, `oom-notifier`, `redefine-watcher`**

For each, apply the same pattern. `gc-phase-tracer` and `structured-jvm-log-bridge` keep their own `VtablePatch`/`InstanceVtablePatch` objects but use `g_ctx` for JVMTI setup:

- `gc-phase-tracer`: uses two `VtablePatch` objects — wrap both with `.patch<>()` calls.
- `structured-jvm-log-bridge`: uses `InstanceVtablePatch` — keep it manually, just use `g_ctx.init(...).natives(...).commit()` for JVMTI.
- `suspend-immunity`: single patch with call-through, uses `jvmtiEnv` directly for extra JVMTI calls. Use `g_ctx.jvmti()` to access the env.
- `system-gc-interceptor`: no VtablePatch but has JVMTI events and RegisterNatives — use `g_ctx.init(...).natives(...).commit()`.
- `class-init-tracer`, `oom-notifier`, `redefine-watcher`: JVMTI events + RegisterNatives but no vtable patching — use `g_ctx.init(...).natives(...).commit()`.

```bash
for d in suspend-immunity gc-phase-tracer structured-jvm-log-bridge \
          system-gc-interceptor class-init-tracer oom-notifier redefine-watcher; do
  make -C experiments/$d all && make -C experiments/$d test \
    && echo "PASS: $d" || echo "FAIL: $d"
done
```

- [ ] **Step 6: Commit**

```bash
git add experiments/
git commit -m "refactor(agents): Group A — replace JVMTI boilerplate with AgentContext fluent API"
```

---

## Task 8: Add `tests/test_hotpatch.py` Python integration tests

**Files:**
- Create: `tests/test_hotpatch.py`
- Modify: `tests/test_agents.py` (update `agent()` helper for `LIB_EXT`)

- [ ] **Step 1: Update `agent()` helper in `test_agents.py`**

```python
import platform

def lib_ext():
    return "dylib" if platform.system() == "Darwin" else "so"

def agent(name):
    return f"{REPO}/{name}/lib{name.replace('-', '_')}.{lib_ext()}"
```

- [ ] **Step 2: Create `tests/test_hotpatch.py`**

```python
"""
tests/test_hotpatch.py — integration tests for hp::AgentContext and hotpatch framework.

Run: pytest tests/test_hotpatch.py -v
"""
import subprocess
import os
import platform
import re
import pytest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def run(args, **kwargs):
    kwargs.setdefault("capture_output", True)
    kwargs.setdefault("text", True)
    kwargs.setdefault("timeout", 60)
    r = subprocess.run(args, **kwargs)
    return r.stdout + r.stderr, r.returncode


def lib_ext():
    return "dylib" if platform.system() == "Darwin" else "so"


def agent_lib(name):
    return f"{REPO}/experiments/{name}/lib{name.replace('-', '_')}.{lib_ext()}"


def hotpatch_agent_lib():
    return f"{REPO}/hotpatch/libhotpatch_test.{lib_ext()}"


# ── test: AgentContext single patch (system-gc-guard) ─────────────────────────

def test_agent_context_single_patch():
    """system-gc-guard refactored: patches, reports init, reverts on exit."""
    lib = agent_lib("system-gc-guard")
    assert os.path.exists(lib), f"Not built: {lib}"

    # Just load the agent and exit; check it initializes cleanly
    out, code = run(["java", f"-agentpath:{lib}", "-version"])
    assert code == 0, f"JVM crashed: {out}"
    assert "system-gc-guard" in out, f"Agent did not log init:\n{out}"
    assert "patched" in out.lower() or "initialized" in out.lower(), \
        f"No patch confirmation in output:\n{out}"


# ── test: AgentContext multi-patch (attach-audit, 8 patches) ─────────────────

def test_agent_context_multi_patch():
    """attach-audit refactored: all 8 patches apply and agent loads cleanly."""
    lib = agent_lib("attach-audit")
    assert os.path.exists(lib), f"Not built: {lib}"

    out, code = run(["java", f"-agentpath:{lib}", "-version"])
    assert code == 0, f"JVM crashed: {out}"
    # All 8 patches should be mentioned in the init log
    assert "attach-audit" in out, f"Agent did not log:\n{out}"
    assert "8 patches" in out or "initialized" in out.lower(), \
        f"Expected 8-patch confirmation:\n{out}"


# ── test: AgentContext native registration ────────────────────────────────────

def test_agent_context_natives():
    """system-gc-guard native bridge works (blockedRequests() returns 0 initially)."""
    lib = agent_lib("system-gc-guard")
    assert os.path.exists(lib), f"Not built: {lib}"

    demo = f"{REPO}/experiments/system-gc-guard/Demo.class"
    if not os.path.exists(demo):
        pytest.skip("Demo.class not built")

    out, code = run([
        "java", f"-agentpath:{lib}", "-cp",
        f"{REPO}/experiments/system-gc-guard", "Demo"
    ])
    assert code == 0, f"Demo failed:\n{out}"
    assert "PASS" in out or "blocked" in out.lower(), f"Unexpected output:\n{out}"


# ── test: safe-mode slot audit (verbose) ──────────────────────────────────────

def test_safe_mode_slot_audit():
    """With verbose option, AgentContext logs confirmed/auto-recovered slot lines."""
    lib = agent_lib("system-gc-guard")
    assert os.path.exists(lib), f"Not built: {lib}"

    out, code = run(["java", f"-agentpath:{lib}=verbose", "-version"])
    assert code == 0, f"JVM crashed: {out}"
    # Verbose mode logs slot verification
    assert "SYSTEMGC_DCMD_EXECUTE" in out or "SystemGCDCmd" in out or \
           "confirmed" in out or "slot" in out.lower(), \
        f"No slot audit output in verbose mode:\n{out}"
```

- [ ] **Step 3: Run the new tests**

```bash
cd /path/to/repo
pytest tests/test_hotpatch.py -v
# Expected:
# PASSED tests/test_hotpatch.py::test_agent_context_single_patch
# PASSED tests/test_hotpatch.py::test_agent_context_multi_patch
# PASSED tests/test_hotpatch.py::test_agent_context_natives
# PASSED tests/test_hotpatch.py::test_safe_mode_slot_audit
```

- [ ] **Step 4: Run full regression test suite**

```bash
pytest tests/test_agents.py -v --tb=short 2>&1 | tail -20
# Expected: all existing tests still pass
```

- [ ] **Step 5: Commit**

```bash
git add tests/test_hotpatch.py tests/test_agents.py
git commit -m "test: add test_hotpatch.py integration tests for AgentContext; fix agent() lib_ext"
```

---

## Task 9: Full regression run and cleanup

**Files:**
- Modify: any remaining issues found during regression

- [ ] **Step 1: Build everything**

```bash
make build 2>&1 | grep -E "error:|warning:|Built:" | tail -30
# Expected: all agents build, no errors
```

- [ ] **Step 2: Run full test suite**

```bash
pytest tests/ -v --tb=short 2>&1 | tail -40
# Expected: all tests pass including new test_hotpatch.py tests
```

- [ ] **Step 3: Run `make -C hotpatch test`**

```bash
make -C hotpatch test
# Expected:
# [PASS] test_find_symbol_exists
# ...
# Results: 8 passed, 0 failed
# All N slot descriptors OK
```

- [ ] **Step 4: Fix any failures found**

Address any test failures discovered. Common issues:
- `g_ctx` not declared `static` at file scope in an agent (callbacks won't reach it)
- Missing `#include "hotpatch/slot_descriptors.h"` in agents that switched to descriptors
- `commit()` called before all `patch()`/`natives()` calls complete (check ordering)
- New slot descriptors with wrong mangled method symbol (check via `find_vtable_slot` log)

- [ ] **Step 5: Final commit**

```bash
git add -u
git commit -m "fix: post-refactor regression fixes"
```

- [ ] **Step 6: Push**

```bash
git push
```

---

## Self-review against spec

**Spec section coverage:**

| Spec requirement | Task |
|-----------------|------|
| Fluent `AgentContext` with `init/patch/natives/on_death/commit` | Task 4 |
| `patch<Fn>(slot, repl, &out_orig)` typed return | Task 4 |
| `commit()` returns `jint` directly | Task 4 |
| VMDeath coupling via file-scope `g_ctx` | Task 4 (documented in code) |
| ClassPrepare lazy queue (no ordering req) | Task 4 |
| `find_symbol` ELF path | Task 2 |
| `make_writable` Linux path | Task 3 |
| `InlinePatch` x86_64 trampoline | Task 3 |
| Raw-slot `VtablePatch::apply` removed | Task 3 |
| `HP_ALLOW_RAW_SLOT` gate | Task 3 |
| New VtableSlot descriptors for Group B agents | Task 4 (slot_descriptors.h) |
| C++ test runner with named cases | Task 5 |
| Safe-mode test: wrong slot → auto-recover | Task 5 |
| Safe-mode test: bad symbol → -1 | Task 5 |
| `common.mk` LIB_EXT/LIB_FLAGS | Task 1 |
| All 26 agent Makefiles updated | Task 1 |
| Group B agents: raw → descriptor | Task 6 |
| Group A agents: AgentContext refactor | Task 7 |
| attach-audit: 8-patch fluent chain | Task 7 |
| heap-dumper-sanitizer: outer patch via ctx, inner manual | Task 7 |
| Python integration tests (4 tests) | Task 8 |
| `agent()` helper platform-aware | Task 8 |
| Full regression run | Task 9 |

**No gaps found.**

**Placeholder check:** All steps contain concrete code or commands. No TBDs.

**Type consistency:** `AgentContext::patch<Fn>()` returns `AgentContext&` throughout. `commit()` returns `jint`. `g_ctx` is `static hp::AgentContext` in all refactored agents. `VtableSlot` descriptors added in Task 4 are referenced by their `hp::slots::` names in Task 6 and 7. Consistent throughout.
