/*
 * method-call-counter — per-method interpreted-call counting via _i2i_entry
 *
 * For each requested method (option: method=pkg.Class.method, repeatable):
 *   1. resolve the jmethodID -> Method* (Method::checked_resolve_jmethod_id)
 *   2. build a tiny aarch64/x86_64 "counting forwarder" stub in a JIT page:
 *      atomically increment a per-method counter, then branch to the method's
 *      ORIGINAL _i2i_entry — the real method always executes.
 *   3. atomically swap Method::_i2i_entry (offset from gHotSpotVMStructs)
 *   4. mark the method not compilable (Method::set_not_compilable) AND not
 *      inlinable (MethodFlags dont_inline bit) so counting stays exact past
 *      the compile threshold: the VM keeps routing the target through
 *      _i2i_entry forever, and compiled CALLERS still arrive there via c2i
 *      adapters — a not-compilable callee alone can still be inlined into a
 *      hot (OSR/C1/C2-compiled) caller, which would silently bypass the stub.
 *
 * Dispatch coverage: invoke* handlers read _from_interpreted_entry (which, for
 * a normal method on SapMachine 25 aarch64, IS the generic interpreter entry
 * — same pointer as _i2i_entry), while JIT c2i adapters read _i2i_entry. Both
 * slots are swapped to the stub; the stub forwards to the original _i2i_entry
 * so interpreter->interpreter and compiled->interpreted calls are all counted.
 *
 * Method::_flags (MethodFlags, u4) is not exported in gHotSpotVMStructs; its
 * offset is derived at load time from its exported neighbours: it is the u4
 * directly before Method::_intrinsic_id and directly after the later of
 * _access_flags / _vtable_index (true for JDK 21 through 26).  If that layout
 * check fails the flag bits are left alone and only the entry swap is done.
 *
 * Limitations:
 *  - aarch64 (ARMv8.1 LSE STADD stub) and Linux x86_64 (LOCK INC stub via
 *    r11). The agent stays inert elsewhere; the demo then prints SKIP-ARCH.
 *  - native/abstract methods must not be targeted (no generic _i2i_entry).
 *  - if Method::set_not_compilable or the _flags offset cannot be resolved,
 *    counting still works but compiled executions of the target stop
 *    incrementing the counter (exact under -Xint).
 *
 * All patches are reverted on VMDeath and Agent_OnUnload, including the
 * not-compilable flag bits (same CAS pattern as jit-suppressor's allow()).
 *
 * Java API (registered via JVMTI ClassPrepare on LDemo;):
 *   public static native long   totalCalls();
 *   public static native String callSummary();  // METHOD-COUNTER <name>=<n> ... total=<n>
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia (needs LSE); OpenJDK 25 Linux x86_64.
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "hotpatch/jit_memory.h"
#include "hotpatch/method_entry_patch.h"
#include "hotpatch/vmstructs.h"

#include <jvmti.h>
#include <jni.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(__linux__) && defined(__aarch64__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

// ---------------------------------------------------------------------------
// Configuration and bookkeeping
// ---------------------------------------------------------------------------

static constexpr int kMaxTargets = 16;
static constexpr size_t kStubBytes = 0x80; // 56 bytes used, padded
static constexpr size_t kPageSize = 4096;
static_assert(kMaxTargets * kStubBytes <= kPageSize, "all stubs must fit in one JIT page");

struct Target {
    std::string class_name; // internal form: "com/acme/Foo"
    std::string method_name;
    bool done = false;
};

struct Slot {
    char display[128] = {0}; // "Foo.method" as given on the command line
    std::atomic<uint64_t> count{0};
    void* method_ptr = nullptr;
    void* orig_i2i = nullptr;
    void* orig_from_interpreted = nullptr;
    bool nc_set = false;
    bool di_set = false;
    bool active = false;
};

static jvmtiEnv* g_jvmti = nullptr;
static hp::MethodEntryOffsets g_offsets;
static hp::resolve_jmethod_id_fn g_resolver = nullptr;

typedef void (*set_not_compilable_fn)(void* method, const char* reason, int comp_level,
                                      bool report);
static set_not_compilable_fn g_set_not_compilable = nullptr;

static Target g_targets[kMaxTargets];
static int g_target_count = 0;
static Slot g_slots[kMaxTargets];
static std::atomic<bool> g_setup_done{false};
static void* g_stub_page = nullptr;

// MethodFlags::_status bits (methodFlags.hpp):
//   bit 8  is_not_c2_compilable  (0x100)
//   bit 9  is_not_c1_compilable  (0x200)
//   bit 12 dont_inline           (0x1000)
// Only bits this agent set itself are ever cleared (Slot.nc_set / Slot.di_set).
static constexpr uint32_t kNotCompilableBits = 0x300u;
static constexpr uint32_t kDontInlineBit = 0x1000u;
// Offset of Method::_flags, or -1 if it could not be derived (see header).
static int g_method_flags_offset = -1;

static std::atomic<uint32_t>* method_flags(void* method_ptr) {
    return reinterpret_cast<std::atomic<uint32_t>*>((char*)method_ptr + g_method_flags_offset);
}

// ---------------------------------------------------------------------------
// Options: method=pkg.Class.name (repeatable, comma-separated)
// ---------------------------------------------------------------------------

static void parse_options(const char* options) {
    if (!options) return;
    std::string opt(options);
    size_t pos = 0;
    while (pos < opt.size()) {
        size_t comma = opt.find(',', pos);
        if (comma == std::string::npos) comma = opt.size();
        std::string tok = opt.substr(pos, comma - pos);
        pos = comma + 1;
        if (tok.empty() || hp::is_log_keyword(tok.c_str())) continue;
        if (tok.rfind("method=", 0) != 0) {
            HP_ERR("method-call-counter: unknown option '%s' — ignored", tok.c_str());
            continue;
        }
        if (g_target_count >= kMaxTargets) {
            HP_ERR("method-call-counter: target cap (%d) reached — ignoring '%s'", kMaxTargets,
                   tok.c_str());
            continue;
        }
        std::string spec = tok.substr(strlen("method="));
        size_t dot = spec.rfind('.');
        if (dot == std::string::npos || dot == 0 || dot == spec.size() - 1) {
            HP_ERR("method-call-counter: malformed target '%s' (want Class.method)", spec.c_str());
            continue;
        }
        Target t;
        t.class_name = spec.substr(0, dot);
        for (char& c : t.class_name) {
            if (c == '.') c = '/';
        }
        t.method_name = spec.substr(dot + 1);
        g_targets[g_target_count++] = std::move(t);
    }
}

// ---------------------------------------------------------------------------
// aarch64 counting-forwarder stub emission
// ---------------------------------------------------------------------------

// The stub is aarch64 machine code and needs ARMv8.1 LSE (STADD); all Apple
// silicon qualifies.  Everywhere else the agent stays inert.
static bool cpu_supported() {
#if defined(__aarch64__) && defined(__APPLE__)
    int value = 0;
    size_t size = sizeof(value);
    return sysctlbyname("hw.optional.armv8_1_atomics", &value, &size, nullptr, 0) == 0 &&
           value == 1;
#elif defined(__aarch64__) && defined(__linux__)
    return (getauxval(AT_HWCAP) & HWCAP_ATOMICS) != 0;
#elif defined(__x86_64__) && defined(__linux__)
    return true; // LOCK INC is baseline x86_64
#else
    return false;
#endif
}

#if defined(__x86_64__)
// x86_64 stub layout (byte offsets from base):
//   0  push r11                  41 53
//   2  movabs r11, <counter>     49 BB imm64
//  12  lock inc qword [r11]      F0 49 FF 03
//  16  pop r11                   41 5B
//  18  jmp [rip+0]               FF 25 00 00 00 00
//  24  .quad forward_target
//
// Register contract: at an interpreter entry (i2i from invoke* handlers or
// from c2i adapters) rbx=Method*, r13=sender sp, rax/rdx/rcx/rsi/rdi etc. may
// carry call state (return address, argument/flags), so none of them are
// touched. r11 (rscratch2) is only HotSpot-internal scratch; it is still
// saved/restored with push/pop (the return address sits at [rsp], nothing
// reads below rsp) so the stub is fully transparent. Flags are dead on entry.
static void* emit_counting_forwarder(uint8_t* page, size_t slot_off, std::atomic<uint64_t>* counter,
                                     void* forward_target) {
    uint8_t* base = page + slot_off;
    uint8_t* p = base;
    *p++ = 0x41;
    *p++ = 0x53; // push r11
    *p++ = 0x49;
    *p++ = 0xBB; // movabs r11, imm64
    const uint64_t counter_addr = reinterpret_cast<uint64_t>(counter);
    std::memcpy(p, &counter_addr, 8);
    p += 8;
    *p++ = 0xF0;
    *p++ = 0x49;
    *p++ = 0xFF;
    *p++ = 0x03; // lock inc qword [r11]
    *p++ = 0x41;
    *p++ = 0x5B; // pop r11
    *p++ = 0xFF;
    *p++ = 0x25;
    std::memset(p, 0, 4); // jmp [rip+0] -> literal right after
    p += 4;
    const uint64_t forward_addr = reinterpret_cast<uint64_t>(forward_target);
    std::memcpy(p, &forward_addr, 8);
    return base;
}
#else
// Stub layout (word offsets from base):
//   0  sub  sp, sp, #16          save a 16-byte scratch slot
//   1  stp  x16, x17, [sp]       save rscratch1/2 (both clobbered below)
//   2  ldr  x17, [base+40]       counter literal
//   3  mov  x16, #1
//   4  stadd x16, [x17]          relaxed atomic increment (LSE)
//   5  ldp  x16, x17, [sp]       restore rscratch1/2
//   6  add  sp, sp, #16
//   7  ldr  x17, [base+48]       forward target literal
//   8  br   x17                  tail-jump to the original _i2i_entry
//   9  nop                       keeps the literals 8-byte aligned
//  10  .quad counter
//  12  .quad forward_target
//
// Register contract: the interpreter's i2i entry and c2i adapters treat
// x16/x17 (rscratch1/2) as dead on entry — HotSpot's own generated entries
// clobber them from the first instruction — so stp/ldp around the bump is all
// the protection the call state needs. x0-x7, x9-x11 and x28 (rmethod) are
// never touched.
//
// Encodings verified against clang+otool disassembly.
static void* emit_counting_forwarder(uint8_t* page, size_t slot_off, std::atomic<uint64_t>* counter,
                                     void* forward_target) {
    static const uint32_t kCode[] = {
        0xd10043ffu, // 0: sub sp, sp, #16
        0xa90047f0u, // 1: stp x16, x17, [sp]
        0x58000111u, // 2: ldr x17, [pc + 32]   -> literal at base+40
        0xd2800030u, // 3: mov x16, #1
        0xf830023fu, // 4: stadd x16, [x17]
        0xa94047f0u, // 5: ldp x16, x17, [sp]
        0x910043ffu, // 6: add sp, sp, #16
        0x580000b1u, // 7: ldr x17, [pc + 20]   -> literal at base+48
        0xd61f0220u, // 8: br x17
        0xd503201fu, // 9: nop
    };
    uint8_t* base = page + slot_off;
    std::memcpy(base, kCode, sizeof(kCode));
    const uint64_t counter_addr = reinterpret_cast<uint64_t>(counter);
    const uint64_t forward_addr = reinterpret_cast<uint64_t>(forward_target);
    std::memcpy(base + 40, &counter_addr, sizeof(counter_addr));
    std::memcpy(base + 48, &forward_addr, sizeof(forward_addr));
    return base;
}
#endif

// ---------------------------------------------------------------------------
// Patch application
// ---------------------------------------------------------------------------

// Serializes the whole patch path in apply_targets_for_class(): ClassPrepare
// events for different target classes can fire concurrently on different
// class-loader threads, and the VMInit sweep can overlap them too. Without
// this, two racing patches could claim the same Slot or double-patch one
// Method* (the second would capture the stub as its "orig" and chain stubs +
// double-count). Load-time path only — never taken from a hot replacement,
// so a plain mutex is safe here.
static std::mutex g_patch_mutex;

// Caller must hold g_patch_mutex (see apply_targets_for_class).
static bool patch_method(jmethodID mid, const char* display) {
    jboolean is_native = JNI_FALSE;
    if (g_jvmti->IsMethodNative(mid, &is_native) != JVMTI_ERROR_NONE || is_native == JNI_TRUE) {
        HP_ERR("method-call-counter: %s is native — cannot patch (no generic _i2i_entry)", display);
        return false;
    }

    void* method_ptr = g_resolver(reinterpret_cast<void*>(mid));
    if (!method_ptr) {
        HP_ERR("method-call-counter: checked_resolve_jmethod_id returned null for %s", display);
        return false;
    }
    for (int i = 0; i < kMaxTargets; i++) {
        if (g_slots[i].active && g_slots[i].method_ptr == method_ptr) {
            HP_INFO("method-call-counter: %s already patched — skipping duplicate", display);
            return true;
        }
    }

    int slot = -1;
    for (int i = 0; i < kMaxTargets; i++) {
        if (!g_slots[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        HP_ERR("method-call-counter: slot table full — %s not patched", display);
        return false;
    }

    Slot& s = g_slots[slot];
    auto* i2i_slot = reinterpret_cast<void**>((char*)method_ptr + g_offsets.i2i_entry);
    auto* interp_slot =
        reinterpret_cast<void**>((char*)method_ptr + g_offsets.from_interpreted_entry);
    s.orig_i2i = *i2i_slot;
    s.orig_from_interpreted = *interp_slot;
    // On SapMachine 25 aarch64 both fields hold the same generic entry for
    // normal methods; they are distinct anyway (e.g. reflectively linked or
    // abstract paths), so both are captured and restored independently.
    if (!s.orig_i2i) {
        HP_ERR("method-call-counter: %s has a null _i2i_entry — not patched", display);
        return false;
    }

    uint8_t* stub_mem = (uint8_t*)g_stub_page + slot * kStubBytes;
    hp::jit_write_begin(stub_mem, kStubBytes);
    void* stub =
        emit_counting_forwarder((uint8_t*)g_stub_page, slot * kStubBytes, &s.count, s.orig_i2i);
    hp::jit_write_end(stub_mem, kStubBytes);

    // Atomic entry-point swaps; concurrent dispatchers get old or new entry.
    // invoke* handlers dispatch through _from_interpreted_entry, c2i adapters
    // through _i2i_entry — patch both.
    hp::write_ptr_atomic(i2i_slot, stub);
    hp::write_ptr_atomic(interp_slot, stub);

    s.method_ptr = method_ptr;
    s.active = true;
    snprintf(s.display, sizeof(s.display), "%s", display);

    // Keep counting exact past the compile threshold.  Both steps need the
    // derived Method::_flags offset — set_not_compilable writes the same
    // word, and revert must be able to clear what we set.
    if (g_method_flags_offset < 0 || !g_set_not_compilable) {
        HP_INFO("method-call-counter: WARNING: cannot mark %s not-compilable/dont-inline; "
                "counts may stop once it or its callers are JIT-compiled",
                display);
    } else {
        g_set_not_compilable(method_ptr, "method-call-counter", -1, false);
        s.nc_set = true;
        // set_not_compilable alone is NOT enough: hot callers (C1 full-profile,
        // C2/OSR) happily inline a not-compilable callee, and an inlined body
        // never touches _i2i_entry.  Method::set_dont_inline is header-inline
        // (no runtime symbol), so set the dont_inline status bit directly —
        // both C1 and C2 refuse to inline it.
        method_flags(method_ptr)->fetch_or(kDontInlineBit, std::memory_order_seq_cst);
        s.di_set = true;
    }

    HP_INFO("method-call-counter: patched %s (Method*=%p orig_i2i=%p stub=%p)", display, method_ptr,
            s.orig_i2i, stub);
    return true;
}

// Called with klass in a prepared state: either from the ClassPrepare event or
// from the VMInit sweep over GetLoadedClasses. class_sig is "Lcom/acme/Foo;".
static void apply_targets_for_class(jclass klass, const std::string& class_sig) {
    // Concurrent ClassPrepare on different loader threads / VMInit sweep overlap:
    // serialize the whole done-check + patch sequence (see g_patch_mutex).
    std::lock_guard<std::mutex> patch_lock(g_patch_mutex);
    for (int t = 0; t < g_target_count; t++) {
        if (g_targets[t].done) continue;
        if (class_sig != "L" + g_targets[t].class_name + ";") continue;

        jint method_count = 0;
        jmethodID* methods = nullptr;
        jvmtiError err = g_jvmti->GetClassMethods(klass, &method_count, &methods);
        if (err != JVMTI_ERROR_NONE || !methods) {
            HP_ERR("method-call-counter: GetClassMethods failed for %s", class_sig.c_str());
            return;
        }
        std::string display = g_targets[t].class_name + "." + g_targets[t].method_name;
        bool patched = false;
        for (jint i = 0; i < method_count && !patched; i++) {
            char* name = nullptr;
            if (g_jvmti->GetMethodName(methods[i], &name, nullptr, nullptr) != JVMTI_ERROR_NONE ||
                !name)
                continue;
            bool match = (g_targets[t].method_name == name);
            g_jvmti->Deallocate(reinterpret_cast<unsigned char*>(name));
            if (match) patched = patch_method(methods[i], display.c_str());
        }
        g_jvmti->Deallocate(reinterpret_cast<unsigned char*>(methods));
        if (!patched) {
            HP_ERR("method-call-counter: no patchable method %s in %s", display.c_str(),
                   class_sig.c_str());
        }
        g_targets[t].done = true; // don't retry (first-overload-only limitation)
    }
}

// ---------------------------------------------------------------------------
// Java-visible API on LDemo;
// ---------------------------------------------------------------------------

static jlong JNICALL n_total_calls(JNIEnv*, jclass) {
    uint64_t total = 0;
    for (int i = 0; i < kMaxTargets; i++)
        total += g_slots[i].count.load(std::memory_order_relaxed);
    return (jlong)total;
}

static void build_summary(char* buf, size_t len) {
    size_t used = (size_t)snprintf(buf, len, "METHOD-COUNTER");
    uint64_t total = 0;
    for (int i = 0; i < kMaxTargets; i++) {
        total += g_slots[i].count.load(std::memory_order_relaxed);
        if (!g_slots[i].active) continue;
        const char* slash = std::strrchr(g_slots[i].display, '/');
        used +=
            (size_t)snprintf(buf + used, used < len ? len - used : 0, " %s=%llu",
                             slash ? slash + 1 : g_slots[i].display,
                             (unsigned long long)g_slots[i].count.load(std::memory_order_relaxed));
    }
    snprintf(buf + used, used < len ? len - used : 0, " total=%llu", (unsigned long long)total);
}

static jstring JNICALL n_call_summary(JNIEnv* jni, jclass) {
    char buf[1024];
    build_summary(buf, sizeof(buf));
    return jni->NewStringUTF(buf);
}

static const JNINativeMethod kNatives[] = {
    {const_cast<char*>("totalCalls"), const_cast<char*>("()J"), (void*)n_total_calls},
    {const_cast<char*>("callSummary"), const_cast<char*>("()Ljava/lang/String;"),
     (void*)n_call_summary},
};

// ---------------------------------------------------------------------------
// JVMTI callbacks
// ---------------------------------------------------------------------------

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* jni, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    std::string class_sig(sig);
    g_jvmti->Deallocate((unsigned char*)sig);

    if (class_sig == "LDemo;") {
        // Any user app class named "Demo" (default package) triggers this path:
        // if it doesn't declare our natives, RegisterNatives throws — the pending
        // exception must not escape the JVMTI callback or the class fails to init.
        jint rc =
            jni->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
        if (rc != JNI_OK) {
            if (jni->ExceptionCheck()) jni->ExceptionClear();
            HP_ERR("method-call-counter: RegisterNatives on Demo failed (rc=%d) — "
                   "class does not declare totalCalls/callSummary; Java API unavailable",
                   (int)rc);
        }
    }
    if (!g_setup_done.load(std::memory_order_acquire)) return;
    apply_targets_for_class(klass, class_sig);
}

static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv*, jthread) {
    g_setup_done.store(true, std::memory_order_release);

    // Sweep already-loaded classes so targets prepared before VMInit
    // (e.g. java.lang.*) are still caught.
    jint count = 0;
    jclass* classes = nullptr;
    if (g_jvmti->GetLoadedClasses(&count, &classes) != JVMTI_ERROR_NONE || !classes) {
        HP_ERR("method-call-counter: GetLoadedClasses failed");
        return;
    }
    for (jint i = 0; i < count; i++) {
        char* sig = nullptr;
        if (g_jvmti->GetClassSignature(classes[i], &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
            continue;
        std::string class_sig(sig);
        g_jvmti->Deallocate((unsigned char*)sig);
        apply_targets_for_class(classes[i], class_sig);
    }
    g_jvmti->Deallocate((unsigned char*)classes);

    for (int t = 0; t < g_target_count; t++) {
        if (!g_targets[t].done) {
            HP_INFO("method-call-counter: waiting for %s.%s (class not yet prepared)",
                    g_targets[t].class_name.c_str(), g_targets[t].method_name.c_str());
        }
    }
}

static void revert_all() {
    // Snapshot the per-method counts while the slots are still active —
    // build_summary() only lists active slots.
    char summary[1024];
    build_summary(summary, sizeof(summary));

    int patched = 0;
    for (int i = 0; i < kMaxTargets; i++) {
        Slot& s = g_slots[i];
        if (!s.active) continue;
        auto* i2i_slot = reinterpret_cast<void**>((char*)s.method_ptr + g_offsets.i2i_entry);
        auto* interp_slot =
            reinterpret_cast<void**>((char*)s.method_ptr + g_offsets.from_interpreted_entry);
        hp::write_ptr_atomic(i2i_slot, s.orig_i2i);
        hp::write_ptr_atomic(interp_slot, s.orig_from_interpreted);
        if (s.nc_set || s.di_set) {
            uint32_t mask = (s.nc_set ? kNotCompilableBits : 0u) | (s.di_set ? kDontInlineBit : 0u);
            method_flags(s.method_ptr)->fetch_and(~mask, std::memory_order_seq_cst);
            s.nc_set = false;
            s.di_set = false;
        }
        s.active = false;
        s.method_ptr = nullptr;
        patched++;
    }
    if (patched > 0) {
        HP_INFO("method-call-counter: %s", summary);
        HP_INFO("method-call-counter: reverted %d Method* patch(es)", patched);
    }
    if (g_stub_page) {
        hp::free_jit_page(g_stub_page, kPageSize);
        g_stub_page = nullptr;
    }
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    revert_all();
}

// ---------------------------------------------------------------------------
// Agent entry point
// ---------------------------------------------------------------------------

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* /*reserved*/) {
    hp::g_log_level = hp::parse_log_level(options);
    parse_options(options);

    if (g_target_count == 0) {
        HP_INFO("method-call-counter loaded (no targets — pass method=pkg.Class.name)");
        HP_INFO("method-call-counter: nothing to do; staying inert");
        return JNI_OK;
    }
    if (!cpu_supported()) {
        HP_ERR("method-call-counter: needs aarch64 (ARMv8.1 LSE) or Linux x86_64 — staying inert");
        return JNI_OK;
    }

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK || !g_jvmti) {
        HP_ERR("method-call-counter: no JVMTI env");
        return JNI_ERR;
    }
    if (!hp::read_method_entry_offsets(g_offsets)) return JNI_ERR;

    g_resolver = hp::find_resolve_jmethod_id();
    if (!g_resolver) {
        HP_ERR("method-call-counter: Method::checked_resolve_jmethod_id not found");
        return JNI_ERR;
    }
    g_set_not_compilable = (set_not_compilable_fn)hp::find_fn_by_demangled(
        HP_FN_ARGS(Method, set_not_compilable, char const*, int, bool));
    g_method_flags_offset = hp::find_method_flags_offset("method-call-counter");

    g_stub_page = hp::alloc_jit_page(kPageSize);
    if (!g_stub_page) return JNI_ERR;

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    if (!hp::setup_events(g_jvmti, "method-call-counter", cbs,
                          {JVMTI_EVENT_CLASS_PREPARE, JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH}))
        return JNI_ERR;

    HP_INFO("method-call-counter loaded, %d target(s), Method::_flags at +%d", g_target_count,
            g_method_flags_offset);
    for (int t = 0; t < g_target_count; t++) {
        HP_INFO("method-call-counter: target %s.%s", g_targets[t].class_name.c_str(),
                g_targets[t].method_name.c_str());
    }
    return JNI_OK;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* /*vm*/) {
    revert_all();
}
