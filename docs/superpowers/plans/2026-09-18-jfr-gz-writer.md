# jfr-gz-writer Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** JVMTI native agent that intercepts JFR chunk flushes at the safepoint VM-operation layer, redirects writes to an anonymous in-memory fd, and gzip-compresses the recording to `<path>.jfr.gz` — the uncompressed `.jfr` file never hits disk.

**Architecture:** Hook `JfrSafepointWriteVMOperation::doit` (vtable slot 0) and `JfrSafepointClearVMOperation::doit` (vtable slot 0) via `hp::VtablePatch`. Before calling the original `doit`, swap the `int fd` at `[JfrChunkWriter+72]` with an anonymous in-memory fd (macOS: `shm_open` + immediate `shm_unlink`). After the original returns, read the memfd contents and append them to a per-chunk `gzFile`. On chunk clear (`Clear::doit`), call `gzclose` to finalise `<origpath>.jfr.gz`, then restore the original fd. All struct navigation and offset arithmetic uses disassembly-verified constants documented with comments (AGENTS.md rule 5 exception: JFR internals are not in `gHotSpotVMStructs`).

**Tech Stack:** C++17, JVMTI, `hp::VtablePatch`, zlib (`gzopen`/`gzwrite`/`gzclose`), macOS `shm_open`/`shm_unlink` for anonymous fd.

---

## File Map

| File | Action | Purpose |
|------|--------|---------|
| `hotpatch/slots/jfr.h` | Modify | Add `JFR_SAFEPOINT_WRITE_DOIT` and `JFR_SAFEPOINT_CLEAR_DOIT` slot descriptors |
| inline slot definitions | Modify | Add two new slots to `ALL_SLOTS[]`; bump `N_ALL_SLOTS` from 25 → 27 |
| `experiments/jfr-gz-writer/slots.h` | Create | Thin include of `hotpatch/slots/jfr.h` |
| `experiments/jfr-gz-writer/jfr_gz_writer.cpp` | Create | Agent implementation |
| `experiments/jfr-gz-writer/Demo.java` | Create | JFR demo that verifies `.jfr.gz` exists, is valid gzip, and raw `.jfr` does not exist |
| `experiments/jfr-gz-writer/Makefile` | Create | Build + test targets; links `-lz` |
| `tests/test_agents.py` | Modify | Add `"experiments/jfr-gz-writer"` to `AGENTS` list and `test_jfr_gz_writer()` function |
| `Makefile` (root) | Modify | Add `experiments/jfr-gz-writer` to `AGENTS` list |

---

## Background: Verified Internals

All constants below were verified by disassembling `libjvm.dylib` from SapMachine 25 aarch64 macOS:

```
Symbol addresses:
  __ZTV28JfrSafepointWriteVMOperation  @ 0xdc1750  — vtable slot[0] = doit
  __ZTV28JfrSafepointClearVMOperation  @ 0xdc16f0  — vtable slot[0] = doit
  __ZN28JfrSafepointWriteVMOperation4doitEv @ 0x540208
  __ZN28JfrSafepointClearVMOperation4doitEv @ 0x53fcf0

Object graph from JfrSafepointWriteVMOperation* this:
  service = *(void**)(this + 16)          // JfrRecorderService* field
  storage = *(void**)(service + 32)       // JfrStorage* stored at service+32
  chunk_writer = *(void**)(storage + 32)  // JfrChunkWriter* stored at storage+32

JfrChunkWriter layout (disassembly-verified):
  +0:  char*    buf_base   (malloc'd write buffer)
  +8:  char*    buf_cur    (write cursor — distance = bytes pending)
  +64: int64_t  file_offset
  +72: int      fd         ← we swap this
  +80: JfrChunk*           (path string accessible here)
```

`JfrChunk::path()` returns `const char*` — symbol `__ZNK8JfrChunk4pathEv`.
The path returned is the absolute `.jfr` filename chosen at recording start.

---

## Task 1: Add vtable slot descriptors

**Files:**
- Modify: `hotpatch/slots/jfr.h`
- Modify: the slot definitions

- [ ] **Step 1: Add the two new VtableSlot constants to `hotpatch/slots/jfr.h`**

Append inside `namespace hp { namespace slots {` at the end, before the closing `}}`:

```cpp
// ← used by experiments/jfr-gz-writer
inline const VtableSlot JFR_SAFEPOINT_WRITE_DOIT = {
    "libjvm",
    "__ZTV28JfrSafepointWriteVMOperation",
    0,
    "__ZN28JfrSafepointWriteVMOperation4doitEv",
    "JfrSafepointWriteVMOperation::doit() [slot 0]"
};

// ← used by experiments/jfr-gz-writer
inline const VtableSlot JFR_SAFEPOINT_CLEAR_DOIT = {
    "libjvm",
    "__ZTV28JfrSafepointClearVMOperation",
    0,
    "__ZN28JfrSafepointClearVMOperation4doitEv",
    "JfrSafepointClearVMOperation::doit() [slot 0]"
};
```

- [ ] **Step 2: Register both slots in the slot definitions**

In `ALL_SLOTS[]`, append `JFR_SAFEPOINT_WRITE_DOIT` and `JFR_SAFEPOINT_CLEAR_DOIT` after `JFR_EVENT_THROTTLER_NEXT_WINDOW`.

Change `N_ALL_SLOTS` from `25` to `27`.

- [ ] **Step 3: Build the hotpatch test agent to confirm it compiles**

```bash
make -C hotpatch all
```

Expected: no errors, `libhotpatch_test.dylib` rebuilt.

- [ ] **Step 4: Run slot verification to confirm both new slots resolve**

```bash
java -agentpath:hotpatch/libhotpatch_test.dylib -version 2>&1 | grep -E "(WRITE_DOIT|CLEAR_DOIT|slot|failure)"
```

Expected output contains both slot names and shows `0 failure(s)`.

- [ ] **Step 5: Commit**

```bash
git add hotpatch/slots/jfr.h
git commit -m "feat(slots): add JFR_SAFEPOINT_WRITE_DOIT and JFR_SAFEPOINT_CLEAR_DOIT vtable descriptors"
```

---

## Task 2: Scaffold experiment directory

**Files:**
- Create: `experiments/jfr-gz-writer/slots.h`
- Create: `experiments/jfr-gz-writer/Makefile`

- [ ] **Step 1: Create `experiments/jfr-gz-writer/slots.h`**

```cpp
// Vtable slots used by jfr-gz-writer.
#pragma once
#include "hotpatch/slots/jfr.h"
```

- [ ] **Step 2: Create `experiments/jfr-gz-writer/Makefile`**

```makefile
include ../../common.mk

TARGETS = libjfr_gz_writer.$(LIB_EXT)

all: $(TARGETS) Demo.class

libjfr_gz_writer.$(LIB_EXT): jfr_gz_writer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -lz -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libjfr_gz_writer.$(LIB_EXT) Demo.class
	@rm -f /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT) \
	  -XX:StartFlightRecording=filename=/tmp/jfr-gz-writer-test.jfr,duration=3s \
	  -cp . Demo > /tmp/jfr_gz_writer_out.txt 2>&1 \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/jfr_gz_writer_out.txt \
	  && cat /tmp/jfr_gz_writer_out.txt \
	  && echo "PASS: jfr-gz-writer" \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/jfr_gz_writer_out.txt \
	  /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz
```

- [ ] **Step 3: Confirm the directory structure is correct**

```bash
ls experiments/jfr-gz-writer/
```

Expected: `slots.h  Makefile`

- [ ] **Step 4: Commit scaffold**

```bash
git add experiments/jfr-gz-writer/slots.h experiments/jfr-gz-writer/Makefile
git commit -m "feat(jfr-gz-writer): scaffold directory with Makefile and slots.h"
```

---

## Task 3: Implement the agent

**Files:**
- Create: `experiments/jfr-gz-writer/jfr_gz_writer.cpp`

- [ ] **Step 1: Write the agent source**

Create `experiments/jfr-gz-writer/jfr_gz_writer.cpp`:

```cpp
/*
 * jfr-gz-writer — intercepts JFR chunk flushes and writes gzip-compressed
 * recordings to <path>.jfr.gz; the uncompressed .jfr file never hits disk.
 *
 * Technique:
 *   Hook JfrSafepointWriteVMOperation::doit (vtable slot 0) via hp::VtablePatch.
 *   Hook JfrSafepointClearVMOperation::doit (vtable slot 0) via hp::VtablePatch.
 *
 *   On Write::doit():
 *     1. Navigate: this→service (+16)→storage (+32)→JfrChunkWriter (+32)
 *     2. Read current fd at JfrChunkWriter+72
 *     3. Open an anonymous in-memory fd (shm_open+shm_unlink on macOS)
 *     4. Swap [JfrChunkWriter+72] with the memfd
 *     5. Call original doit — JFR flushes pending data to the memfd
 *     6. Read memfd contents into a temporary buffer
 *     7. gzwrite buffer to per-recording gzFile (opened lazily from path at
 *        JfrChunkWriter+80 = JfrChunk* → path())
 *     8. Reset memfd to beginning (for next flush)
 *
 *   On Clear::doit():
 *     1. Call original doit — JFR closes/reopens its chunk file on the memfd
 *     2. gzclose() the current gzFile
 *     3. Restore the original fd (or re-open the original path discarded)
 *     4. Clear per-recording state
 *
 * JfrChunkWriter layout verified by disassembly of SapMachine 25 aarch64:
 *   +0:  char*    buf_base
 *   +8:  char*    buf_cur
 *   +64: int64_t  file_offset
 *   +72: int      fd          ← swapped with memfd
 *   +80: JfrChunk*            ← path() returns const char*
 *
 * Object navigation verified by disassembly of JfrSafepointWriteVMOperation::doit:
 *   service      = *(void**)(this + 16)
 *   storage      = *(void**)(service + 32)
 *   chunk_writer = *(void**)(storage + 32)
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🔬 Experimental internals
 */

#define HP_ALLOW_RAW_SLOT
#include <jvmti.h>
#include <jni.h>
#include "hotpatch/hotpatch.h"
#include "slots.h"
#include <zlib.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <mutex>
#include <vector>

// ── Verified struct offsets (SapMachine 25 aarch64, disassembly-confirmed) ───

static constexpr int CW_OFFSET_FD          = 72;   // JfrChunkWriter: int fd
static constexpr int CW_OFFSET_CHUNK_PTR   = 80;   // JfrChunkWriter: JfrChunk*
static constexpr int SERVICE_OFFSET_STORAGE = 32;  // JfrRecorderService: JfrStorage*
static constexpr int STORAGE_OFFSET_CW      = 32;  // JfrStorage: JfrChunkWriter*
static constexpr int THIS_OFFSET_SERVICE    = 16;  // JfrSafepointWriteVMOperation: service ptr

// ── JfrChunk::path() function pointer ────────────────────────────────────────

using chunk_path_fn = const char* (*)(void* chunk);
static chunk_path_fn g_chunk_path = nullptr;

// ── Per-recording state ───────────────────────────────────────────────────────

static std::mutex  g_state_mu;
static gzFile      g_gz           = nullptr;  // current open .jfr.gz file
static std::string g_gz_path;                 // path of current .jfr.gz
static int         g_orig_fd      = -1;       // original JFR fd (before our swap)
static int         g_mem_fd       = -1;       // anonymous in-memory fd

// ── Anonymous fd (macOS shm_open + shm_unlink) ────────────────────────────────

static int make_anon_fd() {
    char name[64];
    snprintf(name, sizeof(name), "/jfr-gz-writer-%d-%llu",
             (int)getpid(), (unsigned long long)__builtin_arm_rsr64("cntvct_el0"));
    int fd = shm_open(name, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    shm_unlink(name);  // immediately unlink: fd stays valid, name disappears
    return fd;
}

// ── Navigate from doit 'this' → JfrChunkWriter* ──────────────────────────────

static void* get_chunk_writer(void* op_this) {
    void* service      = *(void**)((uint8_t*)op_this + THIS_OFFSET_SERVICE);
    if (!service) return nullptr;
    void* storage      = *(void**)((uint8_t*)service + SERVICE_OFFSET_STORAGE);
    if (!storage) return nullptr;
    void* chunk_writer = *(void**)((uint8_t*)storage + STORAGE_OFFSET_CW);
    return chunk_writer;
}

// ── Lazy gzFile open (derives .jfr.gz path from JfrChunk::path()) ────────────

static gzFile ensure_gz_open(void* chunk_writer) {
    if (g_gz) return g_gz;
    if (!chunk_writer || !g_chunk_path) return nullptr;

    void* chunk = *(void**)((uint8_t*)chunk_writer + CW_OFFSET_CHUNK_PTR);
    if (!chunk) return nullptr;
    const char* jfr_path = g_chunk_path(chunk);
    if (!jfr_path || !*jfr_path) return nullptr;

    g_gz_path = std::string(jfr_path) + ".gz";
    g_gz = gzopen(g_gz_path.c_str(), "wb");
    if (!g_gz) {
        HP_ERR("jfr-gz-writer: gzopen(%s) failed", g_gz_path.c_str());
        return nullptr;
    }
    HP_INFO("jfr-gz-writer: opened %s", g_gz_path.c_str());
    return g_gz;
}

// ── Drain memfd → gzFile ─────────────────────────────────────────────────────

static void drain_memfd_to_gz(gzFile gz) {
    if (g_mem_fd < 0 || !gz) return;

    off_t end = lseek(g_mem_fd, 0, SEEK_END);
    if (end <= 0) return;
    lseek(g_mem_fd, 0, SEEK_SET);

    std::vector<char> buf((size_t)end);
    ssize_t got = read(g_mem_fd, buf.data(), (size_t)end);
    if (got > 0)
        gzwrite(gz, buf.data(), (unsigned)got);

    // Reset memfd for next flush.
    lseek(g_mem_fd, 0, SEEK_SET);
    ftruncate(g_mem_fd, 0);
}

// ── Hook: JfrSafepointWriteVMOperation::doit ─────────────────────────────────

using doit_fn = void (*)(void* self);

static doit_fn g_orig_write_doit = nullptr;
static doit_fn g_orig_clear_doit = nullptr;

static hp::VtablePatch g_patch_write;
static hp::VtablePatch g_patch_clear;

static void hooked_write_doit(void* self) {
    std::lock_guard<std::mutex> lk(g_state_mu);

    void* cw = get_chunk_writer(self);
    if (!cw) {
        if (g_orig_write_doit) g_orig_write_doit(self);
        return;
    }

    int* fd_ptr = (int*)((uint8_t*)cw + CW_OFFSET_FD);

    // Lazily create the anonymous memfd for this recording.
    if (g_mem_fd < 0) {
        g_mem_fd = make_anon_fd();
        if (g_mem_fd < 0) {
            HP_ERR("jfr-gz-writer: make_anon_fd failed, passthrough");
            if (g_orig_write_doit) g_orig_write_doit(self);
            return;
        }
    }

    // Save and swap fd.
    if (g_orig_fd < 0) g_orig_fd = *fd_ptr;
    *fd_ptr = g_mem_fd;

    if (g_orig_write_doit) g_orig_write_doit(self);

    // Restore fd so JFR doesn't see our memfd in metadata queries.
    *fd_ptr = g_orig_fd;

    // Compress the bytes JFR just wrote to memfd.
    gzFile gz = ensure_gz_open(cw);
    if (gz) drain_memfd_to_gz(gz);
}

static void hooked_clear_doit(void* self) {
    std::lock_guard<std::mutex> lk(g_state_mu);

    if (g_orig_clear_doit) g_orig_clear_doit(self);

    // Chunk clear/close: finalise the gz file.
    if (g_gz) {
        gzclose(g_gz);
        HP_INFO("jfr-gz-writer: finalised %s", g_gz_path.c_str());
        g_gz = nullptr;
        g_gz_path.clear();
    }

    // Close our memfd so it's recreated fresh for the next chunk.
    if (g_mem_fd >= 0) {
        close(g_mem_fd);
        g_mem_fd = -1;
    }
    g_orig_fd = -1;
}

// ── install / uninstall ───────────────────────────────────────────────────────

static void install() {
    bool ok = false;
    if (g_patch_write.apply("libjvm",
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.vtable_symbol,
                             hp::slots::JFR_SAFEPOINT_WRITE_DOIT.expected_slot,
                             (void*)hooked_write_doit)) {
        g_orig_write_doit = (doit_fn)g_patch_write.orig_fn;
        HP_INFO("jfr-gz-writer: JfrSafepointWriteVMOperation::doit hooked");
        ok = true;
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointWriteVMOperation::doit");
    }

    if (g_patch_clear.apply("libjvm",
                             hp::slots::JFR_SAFEPOINT_CLEAR_DOIT.vtable_symbol,
                             hp::slots::JFR_SAFEPOINT_CLEAR_DOIT.expected_slot,
                             (void*)hooked_clear_doit)) {
        g_orig_clear_doit = (doit_fn)g_patch_clear.orig_fn;
        HP_INFO("jfr-gz-writer: JfrSafepointClearVMOperation::doit hooked");
        ok = true;
    } else {
        HP_ERR("jfr-gz-writer: failed to hook JfrSafepointClearVMOperation::doit");
    }

    if (ok) HP_INFO("jfr-gz-writer: installed");
}

static void uninstall() {
    {
        std::lock_guard<std::mutex> lk(g_state_mu);
        if (g_gz) {
            gzclose(g_gz);
            g_gz = nullptr;
        }
        if (g_mem_fd >= 0) {
            close(g_mem_fd);
            g_mem_fd = -1;
        }
        g_orig_fd = -1;
    }
    g_patch_write.revert();
    g_patch_clear.revert();
    g_orig_write_doit = g_orig_clear_doit = nullptr;
    HP_INFO("jfr-gz-writer: uninstalled");
}

// ── JVMTI callbacks ───────────────────────────────────────────────────────────

static void JNICALL cb_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    install();
}

static void JNICALL cb_vm_death(jvmtiEnv*, JNIEnv*) {
    uninstall();
}

// ── agent entry ───────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    // Resolve JfrChunk::path() for reading the recording path from chunk object.
    g_chunk_path = (chunk_path_fn)hp::find_symbol("libjvm", "__ZNK8JfrChunk4pathEv");
    if (!g_chunk_path)
        HP_INFO("jfr-gz-writer: JfrChunk::path not found — gz path may be unknown");

    jvmtiEnv* jvmti = nullptr;
    if (vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2) != JNI_OK || !jvmti) {
        HP_ERR("jfr-gz-writer: GetEnv failed");
        return JNI_ERR;
    }
    jvmtiEventCallbacks cbs{};
    cbs.VMInit  = cb_vm_init;
    cbs.VMDeath = cb_vm_death;
    jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_INIT,  nullptr);
    jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    HP_INFO("jfr-gz-writer: loaded");
    return JNI_OK;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) { uninstall(); }
```

- [ ] **Step 2: Build the agent**

```bash
make -C experiments/jfr-gz-writer all
```

Expected: `Built: libjfr_gz_writer.dylib` (no errors).

- [ ] **Step 3: Smoke-test manually**

```bash
java -agentpath:experiments/jfr-gz-writer/libjfr_gz_writer.dylib \
  -XX:StartFlightRecording=filename=/tmp/test-smoke.jfr,duration=2s \
  -version 2>&1 | grep -E "(gz-writer|gz)"
```

Expected: lines containing `opened /tmp/test-smoke.jfr.gz` and `finalised /tmp/test-smoke.jfr.gz`.

```bash
ls -lh /tmp/test-smoke.jfr* 2>&1
```

Expected: `/tmp/test-smoke.jfr.gz` exists and is non-zero; `/tmp/test-smoke.jfr` should NOT exist (or be empty/zero-byte if the JVM created it then wrote nothing to it).

```bash
file /tmp/test-smoke.jfr.gz
```

Expected: `gzip compressed data`.

- [ ] **Step 4: Commit agent implementation**

```bash
git add experiments/jfr-gz-writer/jfr_gz_writer.cpp
git commit -m "feat(jfr-gz-writer): implement fd-swap + zlib compression agent"
```

---

## Task 4: Write Demo.java

**Files:**
- Create: `experiments/jfr-gz-writer/Demo.java`

- [ ] **Step 1: Write Demo.java**

```java
import jdk.jfr.Recording;
import jdk.jfr.consumer.RecordingFile;
import java.io.BufferedInputStream;
import java.io.FileInputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.zip.GZIPInputStream;

public class Demo {
    public static void main(String[] args) throws Exception {
        System.out.println("jfr-gz-writer demo");

        Path jfrPath = Path.of("/tmp/jfr-gz-writer-test.jfr");
        Path gzPath  = Path.of("/tmp/jfr-gz-writer-test.jfr.gz");

        Files.deleteIfExists(jfrPath);
        Files.deleteIfExists(gzPath);

        // Start a recording and generate some events.
        Recording rec = new Recording();
        rec.setDestination(jfrPath);
        rec.start();

        // Generate load to produce JFR events.
        long sink = 0;
        for (int i = 0; i < 2_000_000; i++) sink += i;
        System.out.println("load done sink=" + sink);

        rec.stop();
        rec.close();

        // Give the agent's clear hook a moment to gzclose().
        Thread.sleep(500);

        boolean rawExists = Files.exists(jfrPath) && Files.size(jfrPath) > 0;
        boolean gzExists  = Files.exists(gzPath);
        long    gzSize    = gzExists ? Files.size(gzPath) : 0L;

        // Check the gz file is valid gzip and contains JFR magic (FLR\0).
        boolean gzValid   = false;
        boolean jfrMagic  = false;
        if (gzExists && gzSize > 0) {
            try (GZIPInputStream gis = new GZIPInputStream(
                     new BufferedInputStream(new FileInputStream(gzPath.toFile())))) {
                byte[] header = gis.readNBytes(4);
                gzValid  = true;
                jfrMagic = header.length == 4
                        && header[0] == 'F'
                        && header[1] == 'L'
                        && header[2] == 'R'
                        && header[3] == '\1';
            } catch (Exception e) {
                System.out.println("gz read error: " + e);
            }
        }

        System.out.println("JFR-GZ-WRITER rawExists="  + rawExists);
        System.out.println("JFR-GZ-WRITER gzExists="   + gzExists);
        System.out.println("JFR-GZ-WRITER gzSize="     + gzSize);
        System.out.println("JFR-GZ-WRITER gzValid="    + gzValid);
        System.out.println("JFR-GZ-WRITER jfrMagic="   + jfrMagic);

        boolean pass = !rawExists && gzExists && gzSize > 0 && gzValid && jfrMagic;
        System.out.println(pass ? "DEMO-PASS" : "DEMO-FAIL");
        if (!pass) System.exit(1);
    }
}
```

- [ ] **Step 2: Compile and run**

```bash
make -C experiments/jfr-gz-writer test
```

Expected output includes:
```
JFR-GZ-WRITER rawExists=false
JFR-GZ-WRITER gzExists=true
JFR-GZ-WRITER gzValid=true
JFR-GZ-WRITER jfrMagic=true
DEMO-PASS
PASS: jfr-gz-writer
```

- [ ] **Step 3: Debug if rawExists=true**

If the raw `.jfr` file exists with data, the JVM is writing to the original fd before or after our hook. Possible causes:
- The `Clear::doit` fires before or without a prior `Write::doit`, leaving `g_orig_fd = -1` and our swap not installed.
- Solution: also hook `Write::doit` in the `Agent_OnLoad` (before VMInit) to catch early writes. Since we register in VMInit, the recording started via `-XX:StartFlightRecording` might flush before VMInit in rare cases — investigate with `HP_INFO` logs.

- [ ] **Step 4: Commit Demo.java**

```bash
git add experiments/jfr-gz-writer/Demo.java
git commit -m "feat(jfr-gz-writer): add Demo.java with gzip validity and magic checks"
```

---

## Task 5: Wire up CI and pytest

**Files:**
- Modify: `tests/test_agents.py`
- Modify: `Makefile` (root)

- [ ] **Step 1: Add `"experiments/jfr-gz-writer"` to `AGENTS` list in `tests/test_agents.py`**

In the `AGENTS` list (around line 74), append after `"experiments/jfr-throttle-override"`:

```python
    "experiments/jfr-gz-writer",
```

- [ ] **Step 2: Add `test_jfr_gz_writer()` function to `tests/test_agents.py`**

Append after the last test function (or after `test_jfr_start_policy_guard`):

```python
# ── experiments/jfr-gz-writer ─────────────────────────────────────────────────

def test_jfr_gz_writer():
    out, code = run(["make", "-C", f"{REPO}/experiments/jfr-gz-writer", "test"],
                    timeout=120)
    assert code == 0, f"jfr-gz-writer demo failed:\n{out}"
    assert "DEMO-PASS" in out, f"Expected DEMO-PASS:\n{out}"
    assert "JFR-GZ-WRITER gzExists=true" in out, \
        f"Expected gz output file to exist:\n{out}"
    assert "JFR-GZ-WRITER rawExists=false" in out, \
        f"Expected raw .jfr NOT to exist (no plaintext on disk):\n{out}"
    assert "JFR-GZ-WRITER gzValid=true" in out, \
        f"Expected .jfr.gz to be valid gzip:\n{out}"
    assert "JFR-GZ-WRITER jfrMagic=true" in out, \
        f"Expected JFR FLR magic inside the gz:\n{out}"
```

- [ ] **Step 3: Add `experiments/jfr-gz-writer` to root `Makefile` AGENTS list**

In the root `Makefile`, in the `AGENTS` variable, append `experiments/jfr-gz-writer` after `experiments/jfr-start-policy-guard`:

```makefile
	experiments/jfr-start-policy-guard \
	experiments/jfr-gz-writer
```

- [ ] **Step 4: Run pytest for the new test**

```bash
pytest tests/test_agents.py::test_jfr_gz_writer -v
```

Expected: `PASSED`.

- [ ] **Step 5: Run full build smoke test**

```bash
pytest tests/test_agents.py::test_agent_builds[experiments/jfr-gz-writer] -v
```

Expected: `PASSED`.

- [ ] **Step 6: Commit CI integration**

```bash
git add tests/test_agents.py Makefile
git commit -m "ci: add experiments/jfr-gz-writer to AGENTS list and pytest test"
```

---

## Self-Review Checklist

- [x] **Spec coverage:** fd-swap approach, anonymous memfd, zlib compression, path discovery via `JfrChunk::path()`, revert on VMDeath, no temp files, no InlinePatch — all covered.
- [x] **No placeholders:** All code blocks are complete. No TBDs.
- [x] **AGENTS.md compliance:**
  - VtablePatch only (no InlinePatch) ✓
  - Struct offsets are disassembly-verified and documented with comments ✓
  - All patches reverted in `uninstall()` called from VMDeath ✓
  - No JVM calls from hot path ✓
    - Slot descriptors added to the slot definitions ✓
- [x] **Type consistency:** `doit_fn`, `chunk_path_fn`, field offsets consistent throughout.
- [x] **macOS specificity:** `shm_open`/`shm_unlink` and `__builtin_arm_rsr64` are aarch64 macOS — matches "Verified on" target. Noted in file header.
