/*
 * math_live_agent — intercepts Math.min, Math.max, Math.abs(int),
 * Math.floor(double), and Math.random() via Method* surgery, and hosts a live
 * browser UI at http://localhost:7654 for toggling patches in real time.
 *
 * Technique (no debugger APIs):
 *   1. Walk gHotSpotVMStructs to find byte offsets of Method::_i2i_entry and
 *      Method::_from_interpreted_entry at runtime (version-independent).
 *   2. Locate Method* for each target via Method::checked_resolve_jmethod_id
 *      (private libjvm symbol, found with hp::find_symbol).
 *   3. Allocate per-method RWX stubs with mmap; write aarch64 machine code that
 *      reads args from the Java expression stack (r20/esp), computes the patched
 *      result, and returns — matching the interpreter entry ABI exactly.
 *   4. Overwrite Method::_from_interpreted_entry and _i2i_entry to point at the
 *      stub.  Restore originals on VMDeath.
 *
 * aarch64 interpreter entry ABI (from templateInterpreterGenerator_aarch64.cpp):
 *   r20 (esp)          — Java expression stack pointer; arg0 at [r20], arg1 at [r20+8]
 *   r19 (r19_sender_sp)— caller SP; must be written back to sp before returning
 *   lr                 — return address
 *   return int  → w0 (low 32 bits of x0)
 *   return double → d0 (v0)
 *
 * HTTP API (port 7654, self-contained C++ BSD-socket server):
 *   GET  /         → embedded browser UI
 *   GET  /status   → JSON
 *   POST /control  → {"method":"setMinMode","arg":1}
 *
 * Mode constants:  0 = NORMAL, 1 = RETURN_ZERO, 2 = SWAPPED (min/max only)
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 */

#include "../../hotpatch/hotpatch.h"
#include "hotpatch/hotpatch_jni.h"
#include "hotpatch/jit_memory.h"

#include <jvmti.h>
#include <jni.h>
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

// ─────────────────────────────────────────────────────────────────────────────
// Method indices
// ─────────────────────────────────────────────────────────────────────────────
static constexpr int IDX_MIN = 0;
static constexpr int IDX_MAX = 1;
static constexpr int IDX_RANDOM = 2;
static constexpr int IDX_ABS = 3;
static constexpr int IDX_FLOOR = 4;
static constexpr int N_METHODS = 5;

static const char* k_names[N_METHODS] = {"min", "max", "random", "abs", "floor"};
static const char* k_sigs[N_METHODS] = {"(II)I", "(II)I", "()D", "(I)I", "(D)D"};

// ─────────────────────────────────────────────────────────────────────────────
// Mode constants
// ─────────────────────────────────────────────────────────────────────────────
static constexpr int MODE_NORMAL = 0;
static constexpr int MODE_RETURN_ZERO = 1;
static constexpr int MODE_SWAPPED = 2;

// ─────────────────────────────────────────────────────────────────────────────
// Global state
// ─────────────────────────────────────────────────────────────────────────────
static jvmtiEnv* g_jvmti = nullptr;

static std::atomic<int> g_mode[N_METHODS] = {};      // one per method
static std::atomic<int64_t> g_calls[N_METHODS] = {}; // call counters

static std::atomic<bool> g_random_override{false};
static std::atomic<double> g_random_value{0.42};

// HTTP server
static int g_http_port = 7654;
static pthread_t g_http_thread;
static std::atomic<bool> g_http_running{false};

// ─────────────────────────────────────────────────────────────────────────────
// Method* surgery state
// ─────────────────────────────────────────────────────────────────────────────

// gHotSpotVMStructs layout
struct VMStructEntry {
    const char* type_name;
    const char* field_name;
    const char* type_string;
    int is_static;
    uint64_t offset;
    void* address;
};

// Byte offsets inside Method* (resolved at init from gHotSpotVMStructs)
static int g_off_i2i_entry = -1;
static int g_off_from_interpreted_entry = -1;

// Type: Method* → void (resolved jmethodID)
using resolve_fn_t = void* (*)(void* /*jmethodID*/);
static resolve_fn_t g_resolve_jmethod_id = nullptr;

// Per-method patch state
struct MethodPatch {
    void* method_ptr = nullptr;  // Method* in Metaspace
    void* orig_i2i = nullptr;    // saved original _i2i_entry
    void* orig_interp = nullptr; // saved original _from_interpreted_entry
    void* stub_page = nullptr;   // mmap'd RWX page holding our stubs
    // Pointers into stub_page for each mode
    void* stub_normal = nullptr;
    void* stub_zero = nullptr;
    void* stub_swapped = nullptr; // only valid for min/max
};
static MethodPatch g_patches[N_METHODS];

// ─────────────────────────────────────────────────────────────────────────────
// Read gHotSpotVMStructs to find Method field offsets
// ─────────────────────────────────────────────────────────────────────────────
static bool read_vm_structs() {
    // Entry layout metadata
    void* structs_ptr = hp::find_symbol("libjvm", hp::syms::vmstructs);
    void* stride_ptr = hp::find_symbol("libjvm", hp::syms::vmstructs_entry_stride);
    void* type_off_p = hp::find_symbol("libjvm", hp::syms::vmstructs_type_name_offset);
    void* fld_off_p = hp::find_symbol("libjvm", hp::syms::vmstructs_field_name_offset);
    void* off_off_p = hp::find_symbol("libjvm", hp::syms::vmstructs_offset_offset);

    if (!structs_ptr || !stride_ptr || !type_off_p || !fld_off_p || !off_off_p) {
        fprintf(stderr, "math_live: failed to locate gHotSpotVMStructs metadata\n");
        return false;
    }

    uintptr_t entry = *(uintptr_t*)structs_ptr;
    uint64_t stride = *(uint64_t*)stride_ptr;
    uint64_t t_off = *(uint64_t*)type_off_p;
    uint64_t f_off = *(uint64_t*)fld_off_p;
    uint64_t o_off = *(uint64_t*)off_off_p;

    for (int found = 0; found < 2; entry += stride) {
        const char* type = *(const char**)(entry + t_off);
        const char* field = *(const char**)(entry + f_off);
        if (!type || !field) break;

        if (strcmp(type, "Method") == 0) {
            uint64_t byte_off = *(uint64_t*)(entry + o_off);
            if (strcmp(field, "_i2i_entry") == 0) {
                g_off_i2i_entry = (int)byte_off;
                found++;
            } else if (strcmp(field, "_from_interpreted_entry") == 0) {
                g_off_from_interpreted_entry = (int)byte_off;
                found++;
            }
        }
    }

    if (g_off_i2i_entry < 0 || g_off_from_interpreted_entry < 0) {
        fprintf(stderr,
                "math_live: could not find Method entry offsets in vmStructs "
                "(_i2i=%d _from_interp=%d)\n",
                g_off_i2i_entry, g_off_from_interpreted_entry);
        return false;
    }
    fprintf(stderr, "math_live: Method::_i2i_entry at +%d, _from_interpreted_entry at +%d\n",
            g_off_i2i_entry, g_off_from_interpreted_entry);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// aarch64 stub generation
//
// At entry to any interpreter method stub:
//   r20 (esp)  = Java expression stack; arg0 at [r20+0], arg1 at [r20+8]
//   r19        = sender SP (restore to sp before returning)
//   lr         = return address
//   int result → w0;  double result → d0
//
// Our stubs are leaf functions (no C frame), so no SP alignment needed.
// ─────────────────────────────────────────────────────────────────────────────

// Emit one 32-bit instruction into buf, advance buf.
static void emit(uint32_t** buf, uint32_t insn) {
    *(*buf)++ = insn;
}

// aarch64 encoding helpers
static uint32_t ldr_w(int rd, int rn, int imm12) { // LDR Wd, [Xn, #imm]
    return 0xB9400000u | ((uint32_t)(imm12 / 4) << 10) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
static uint32_t ldr_d(int vd, int rn, int imm12) { // LDR Dd, [Xn, #imm]
    return 0xFD400000u | ((uint32_t)(imm12 / 8) << 10) | ((uint32_t)rn << 5) | (uint32_t)vd;
}
static uint32_t mov_sp(int /*rd_sp*/, int rn) { // MOV SP, Xn  (ADD SP, Xn, #0)
    // ORR X31/XZR,XZR,Xn won't write SP; must use ADD SP,Xn,#0 = 0x9100_0000|Rn<<5|31
    return 0x91000000u | ((uint32_t)rn << 5) | 31u;
}
static uint32_t br_lr() {
    return 0xD65F03C0u;
} // RET
static uint32_t nop() {
    return 0xD503201Fu;
}

// MOV Xd, #imm16 (MOVZ, shift=0)
static uint32_t movz(int rd, uint16_t imm) {
    return 0xD2800000u | ((uint32_t)imm << 5) | (uint32_t)rd;
}
// FMOV Dd, Xn  (GPR→FP, double)
static uint32_t fmov_gp_to_fp(int vd, int rn) {
    return 0x9E670000u | ((uint32_t)rn << 5) | (uint32_t)vd;
}
// CSEL Wd, Wn, Wm, cond  (conditional select, int)
static uint32_t csel_w(int rd, int rn, int rm, int cond) {
    return 0x1A800000u | ((uint32_t)rm << 16) | ((uint32_t)cond << 12) | ((uint32_t)rn << 5) |
           (uint32_t)rd;
}
// CMP Wn, Wm  (SUBS XZR, Wn, Wm)
static uint32_t cmp_w(int rn, int rm) {
    return 0x6B00001Fu | ((uint32_t)rm << 16) | ((uint32_t)rn << 5);
}
// FMOV Dd, #0.0  (FMOV double zero)
static uint32_t fmov_zero_d() {
    // FMOV D0, #0.0 — encode via MOVI V0.2D, #0
    return 0x6F00E400u; // MOVI V0.2D, #0 (all bytes zero)
}
// LDR X0, =ptr_value  — load 64-bit literal from pc+2*4 (after MOV+RET)
static uint32_t ldr_x0_pcrel(int offset_words) {
    // LDR X0, label  where label is offset_words * 4 bytes from this insn
    int imm19 = offset_words & 0x7ffff;
    return 0x58000000u | ((uint32_t)imm19 << 5) | 0; // rd=0 (x0)
}
// BLR X0
static uint32_t blr(int rn) {
    return 0xD63F0000u | ((uint32_t)rn << 5);
}
// MOV X1, Xn
static uint32_t mov_r(int rd, int rn) {
    return 0xAA0003E0u | ((uint32_t)rn << 16) | (uint32_t)rd;
}

/*
 * Build stubs for one method into stub_page (4096 bytes, RWX).
 * Returns pointers to stub_normal, stub_zero, stub_swapped (may be null).
 *
 * idx     — method index (IDX_MIN etc.)
 * page    — RWX memory page
 * counters— pointer to g_calls[idx] atomic, embedded in stubs
 * mode_ptr— pointer to g_mode[idx] atomic, for dynamic dispatch
 */
static void build_stubs(int idx, uint8_t* page, void** out_normal, void** out_zero,
                        void** out_swapped) {
    *out_normal = nullptr;
    *out_zero = nullptr;
    *out_swapped = nullptr;

    uint32_t* p = (uint32_t*)page;

    /*
     * All stubs share a common prologue/epilogue pattern:
     *   1. Increment g_calls[idx] (load/add/store; not atomic but good enough for display)
     *   2. Do the method-specific work
     *   3. MOV SP, r19 (restore caller SP)
     *   4. RET
     *
     * Keeping stubs simple and self-contained.  Each stub is ~12 instructions.
     * Layout in page:
     *   [0x000] stub_normal   (up to 32 insns = 128 bytes)
     *   [0x080] stub_zero     (up to 32 insns = 128 bytes)
     *   [0x100] stub_swapped  (up to 32 insns, min/max only)
     *   [0x200] data area     (g_calls ptr, g_mode ptr, g_random_override ptr, etc.)
     */

    // Data area at offset 0x200
    uint64_t* data = (uint64_t*)(page + 0x200);
    data[0] = (uint64_t)&g_calls[idx];      // [0x200]: calls counter ptr
    data[1] = (uint64_t)&g_mode[idx];       // [0x208]: mode ptr
    data[2] = (uint64_t)&g_random_override; // [0x210]: random_override atomic
    data[3] = (uint64_t)&g_random_value;    // [0x218]: random_value atomic (double)

    // Helper: increment g_calls[idx].  Uses x9, x10.
    // Assumes x9 is free.
    // LDR X10, [page+0x200]     (load calls-counter ptr)
    // LDR X9, [X10]
    // ADD X9, X9, #1
    // STR X9, [X10]
    auto emit_inc_calls = [&](uint32_t** q) {
        // LDR X10, =data[0] via PC-relative:  LDR X10, [pc + delta]
        // We embed the ptr in stub's data section at a known offset.
        // Compute PC-relative offset from current position to data[0].
        ptrdiff_t pc_offset = ((uint8_t*)data - (uint8_t*)*q);
        int imm19 = (int)(pc_offset / 4);
        // LDR X10, label
        emit(q, 0x58000000u | ((uint32_t)(imm19 & 0x7ffff) << 5) | 10u);
        emit(q, 0xF9400140u); // LDR X9, [X10, #0]
        emit(q, 0x91000529u); // ADD X9, X9, #1
        emit(q, 0xF9000149u); // STR X9, [X10, #0]
    };

    // Helper: restore SP from r19 and return
    auto emit_ret = [&](uint32_t** q) {
        emit(q, mov_sp(31 /*sp*/, 19 /*r19*/)); // MOV SP, r19
        emit(q, br_lr());                       // RET
    };

    if (idx == IDX_MIN || idx == IDX_MAX) {
        // --- stub_normal: return correct min(a,b) or max(a,b) ---
        *out_normal = p;
        emit_inc_calls(&p);
        // LDR W0, [r20, #0]  (arg0 = a, top of stack)
        emit(&p, ldr_w(0, 20, 0));
        // LDR W1, [r20, #8]  (arg1 = b, next slot)
        emit(&p, ldr_w(1, 20, 8));
        // CMP W0, W1
        emit(&p, cmp_w(0, 1));
        // CSEL W0, W0, W1, LT  (min: if a<b → a else b)  cond=LT=0xB
        // CSEL W0, W0, W1, GT  (max: if a>b → a else b)  cond=GT=0xC
        int cond = (idx == IDX_MIN) ? 0xB : 0xC;
        emit(&p, csel_w(0, 0, 1, cond));
        emit_ret(&p);
        while ((uintptr_t)p & 0x7f)
            emit(&p, nop()); // pad to 0x80

        // --- stub_zero: always return 0 ---
        *out_zero = p;
        emit_inc_calls(&p);
        emit(&p, movz(0, 0)); // MOV W0, #0
        emit_ret(&p);
        while ((uintptr_t)p & 0xff)
            emit(&p, nop()); // pad to 0x100

        // --- stub_swapped: min returns max(a,b), max returns min(a,b) ---
        *out_swapped = p;
        emit_inc_calls(&p);
        emit(&p, ldr_w(0, 20, 0));
        emit(&p, ldr_w(1, 20, 8));
        emit(&p, cmp_w(0, 1));
        int swap_cond = (idx == IDX_MIN) ? 0xC : 0xB; // reversed
        emit(&p, csel_w(0, 0, 1, swap_cond));
        emit_ret(&p);

    } else if (idx == IDX_ABS) {
        // --- stub_normal: return |a| ---
        *out_normal = p;
        emit_inc_calls(&p);
        emit(&p, ldr_w(0, 20, 0)); // LDR W0, [r20]  (arg)
        // NEG W1, W0
        emit(&p, 0x4B0003E1u); // NEG W1, W0
        // CMP W0, #0
        emit(&p, 0x7100001Fu | (0u << 5)); // SUBS WZR, W0, #0
        // CSEL W0, W0, W1, GE  cond=GE=0xA
        emit(&p, csel_w(0, 0, 1, 0xA));
        emit_ret(&p);
        while ((uintptr_t)p & 0x7f)
            emit(&p, nop());

        // --- stub_zero: always return 0 ---
        *out_zero = p;
        emit_inc_calls(&p);
        emit(&p, movz(0, 0));
        emit_ret(&p);

    } else if (idx == IDX_FLOOR) {
        // --- stub_normal: return floor(a) ---
        *out_normal = p;
        emit_inc_calls(&p);
        emit(&p, ldr_d(0, 20, 0)); // LDR D0, [r20]
        // FRINTM D0, D0  (round toward -inf = floor; ftype=01 for double)
        emit(&p, 0x1E654000u);
        emit_ret(&p);
        while ((uintptr_t)p & 0x7f)
            emit(&p, nop());

        // --- stub_zero: return 0.0 ---
        *out_zero = p;
        emit_inc_calls(&p);
        emit(&p, fmov_zero_d()); // MOVI V0.2D, #0
        emit_ret(&p);

    } else if (idx == IDX_RANDOM) {
        // data[2] = &g_random_override (atomic<bool>)
        // data[3] = &g_random_value    (atomic<double>)
        // Inline stub: check override flag; if set load g_random_value; else return 0.5.
        // No C function call — avoids all C ABI / SP / LR concerns.

        // --- stub_normal: check override, branch, return ---
        *out_normal = p;
        emit_inc_calls(&p); // x9/x10 scratch; data[0]=calls ptr

        // Load &g_random_override from data[2], then load the bool directly
        //   LDR X10, [pc + offset_to_data[2]]  → X10 = &g_random_override
        ptrdiff_t off2 = ((uint8_t*)(data + 2) - (uint8_t*)p);
        emit(&p, 0x58000000u | ((uint32_t)((off2 / 4) & 0x7ffff) << 5) | 10u);
        emit(&p, 0x39400149u); // LDRB W9, [X10]   — load bool (1-byte load, safe)

        // CBNZ W9, override_path
        uint32_t* cbnz_insn = p;
        emit(&p, 0u); // placeholder

        // Fallback path (no override): FMOV D0, #0.5 then return
        emit(&p, 0x1E6C1000u); // FMOV D0, #0.5
        emit_ret(&p);

        // Override path: load &g_random_value from data[3], load double directly
        uint32_t* override_start = p;
        // Patch CBNZ: delta = override_start - cbnz_insn (in words)
        {
            int delta = (int)(override_start - cbnz_insn);
            *cbnz_insn = 0x35000000u | ((uint32_t)(delta & 0x7ffff) << 5) | 9u;
        }
        ptrdiff_t off3 = ((uint8_t*)(data + 3) - (uint8_t*)p);
        emit(&p, 0x58000000u | ((uint32_t)((off3 / 4) & 0x7ffff) << 5) | 10u);
        emit(&p, 0xFD400140u); // LDR D0, [X10]    — load double from atomic<double>
        emit_ret(&p);
        while ((uintptr_t)p & 0x7f)
            emit(&p, nop());

        // --- stub_zero: return 0.0 ---
        *out_zero = p;
        emit_inc_calls(&p);
        emit(&p, fmov_zero_d());
        emit_ret(&p);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Install / switch active stub based on current mode
// ─────────────────────────────────────────────────────────────────────────────
static void set_active_stub(int idx) {
    MethodPatch& mp = g_patches[idx];
    if (!mp.method_ptr) return;

    int mode = g_mode[idx].load(std::memory_order_relaxed);
    // For random: treat RETURN_ZERO as "always 0.0" and NORMAL as dynamic
    void* target = mp.stub_normal;
    if (mode == MODE_RETURN_ZERO && mp.stub_zero) target = mp.stub_zero;
    if (mode == MODE_SWAPPED && mp.stub_swapped) target = mp.stub_swapped;

    void** i2i_ptr = (void**)((uint8_t*)mp.method_ptr + g_off_i2i_entry);
    void** interp_ptr = (void**)((uint8_t*)mp.method_ptr + g_off_from_interpreted_entry);

    // _i2i_entry and _from_interpreted_entry live in Metaspace (normal writable heap)
    // — no vm_protect needed.
    hp::write_ptr_atomic(i2i_ptr, target);
    hp::write_ptr_atomic(interp_ptr, target);
    fprintf(stderr, "math_live: %s mode=%d → stub %p\n", k_names[idx], mode, target);
}

static void patch_method(int idx) {
    MethodPatch& mp = g_patches[idx];
    if (!mp.method_ptr) return;

    // Save originals
    mp.orig_i2i = *(void**)((uint8_t*)mp.method_ptr + g_off_i2i_entry);
    mp.orig_interp = *(void**)((uint8_t*)mp.method_ptr + g_off_from_interpreted_entry);

    set_active_stub(idx);
}

static void unpatch_method(int idx) {
    MethodPatch& mp = g_patches[idx];
    if (!mp.method_ptr || !mp.orig_i2i) return;

    void** i2i_ptr = (void**)((uint8_t*)mp.method_ptr + g_off_i2i_entry);
    void** interp_ptr = (void**)((uint8_t*)mp.method_ptr + g_off_from_interpreted_entry);
    hp::write_ptr_atomic(i2i_ptr, mp.orig_i2i);
    hp::write_ptr_atomic(interp_ptr, mp.orig_interp);
}

// ─────────────────────────────────────────────────────────────────────────────
// Install breakpoints — resolve Method* and allocate/build stubs
// ─────────────────────────────────────────────────────────────────────────────
static void install_patches(JNIEnv* env) {
    if (!g_resolve_jmethod_id) return;

    jclass math = env->FindClass("java/lang/Math");
    if (!math) {
        env->ExceptionClear();
        return;
    }

    for (int i = 0; i < N_METHODS; i++) {
        if (g_patches[i].method_ptr) continue; // already done

        jmethodID mid = env->GetStaticMethodID(math, k_names[i], k_sigs[i]);
        if (!mid) {
            env->ExceptionClear();
            continue;
        }

        void* method_ptr = g_resolve_jmethod_id(mid);
        if (!method_ptr) {
            fprintf(stderr, "math_live: resolve_jmethod_id(%s) returned null\n", k_names[i]);
            continue;
        }

        // Allocate executable stub page via shared helper.
        void* page = hp::alloc_jit_page(4096);
        if (!page) {
            continue;
        }

        hp::jit_write_begin(page, 4096);

        g_patches[i].method_ptr = method_ptr;
        g_patches[i].stub_page = page;

        build_stubs(i, (uint8_t*)page, &g_patches[i].stub_normal, &g_patches[i].stub_zero,
                    &g_patches[i].stub_swapped);

        hp::jit_write_end(page, 4096);

        patch_method(i);
        fprintf(stderr, "math_live: patched Math.%s%s — Method* %p\n", k_names[i], k_sigs[i],
                method_ptr);
    }
    env->DeleteLocalRef(math);
}

// ─────────────────────────────────────────────────────────────────────────────
// HTTP server (BSD sockets, embedded HTML)
// ─────────────────────────────────────────────────────────────────────────────
static const char* get_index_html(); // defined below

static void http_write(int fd, const char* s) {
    ::write(fd, s, strlen(s));
}
static void http_respond(int fd, int code, const char* ct, const char* body, size_t blen) {
    char hdr[512];
    const char* reason = code == 200 ? "OK" : code == 204 ? "No Content" : "Error";
    snprintf(hdr, sizeof(hdr),
             "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
             "Access-Control-Allow-Origin: *\r\n"
             "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
             "Access-Control-Allow-Headers: Content-Type\r\nConnection: close\r\n\r\n",
             code, reason, ct, blen);
    http_write(fd, hdr);
    if (body && blen) ::write(fd, body, blen);
}

static void build_status_json(char* buf, size_t cap) {
    snprintf(buf, cap,
             "{\"agent_loaded\":true,"
             "\"min_mode\":%d,\"max_mode\":%d,\"abs_mode\":%d,\"floor_mode\":%d,"
             "\"random_override\":%s,\"random_value\":%.6f,"
             "\"calls\":{\"min\":%lld,\"max\":%lld,\"random\":%lld,\"abs\":%lld,\"floor\":%lld}}",
             g_mode[IDX_MIN].load(), g_mode[IDX_MAX].load(), g_mode[IDX_ABS].load(),
             g_mode[IDX_FLOOR].load(), g_random_override.load() ? "true" : "false",
             g_random_value.load(), (long long)g_calls[IDX_MIN].load(),
             (long long)g_calls[IDX_MAX].load(), (long long)g_calls[IDX_RANDOM].load(),
             (long long)g_calls[IDX_ABS].load(), (long long)g_calls[IDX_FLOOR].load());
}

// Minimal JSON readers
static int json_int(const char* b, const char* k) {
    char key[64];
    snprintf(key, sizeof(key), "\"%s\"", k);
    const char* p = strstr(b, key);
    if (!p) return 0;
    p += strlen(key);
    while (*p && (*p == ':' || *p == ' '))
        p++;
    return atoi(p);
}
static double json_double(const char* b, const char* k) {
    char key[64];
    snprintf(key, sizeof(key), "\"%s\"", k);
    const char* p = strstr(b, key);
    if (!p) return 0.0;
    p += strlen(key);
    while (*p && (*p == ':' || *p == ' '))
        p++;
    return atof(p);
}
static bool json_bool(const char* b, const char* k) {
    char key[64];
    snprintf(key, sizeof(key), "\"%s\"", k);
    const char* p = strstr(b, key);
    if (!p) return false;
    p += strlen(key);
    while (*p && (*p == ':' || *p == ' '))
        p++;
    return strncmp(p, "true", 4) == 0;
}
static void json_str(const char* b, const char* k, char* out, size_t cap) {
    char key[64];
    snprintf(key, sizeof(key), "\"%s\"", k);
    const char* p = strstr(b, key);
    if (!p) {
        out[0] = 0;
        return;
    }
    p += strlen(key);
    while (*p && (*p == ':' || *p == ' '))
        p++;
    if (*p == '"') p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap)
        out[i++] = *p++;
    out[i] = 0;
}

static void handle_control(const char* body, char* reply, size_t rcap) {
    char method[64];
    json_str(body, "method", method, sizeof(method));
    int set_mode_idx = -1;

    if (!strcmp(method, "setMinMode")) {
        g_mode[IDX_MIN].store(json_int(body, "arg"));
        set_mode_idx = IDX_MIN;
    } else if (!strcmp(method, "setMaxMode")) {
        g_mode[IDX_MAX].store(json_int(body, "arg"));
        set_mode_idx = IDX_MAX;
    } else if (!strcmp(method, "setAbsMode")) {
        g_mode[IDX_ABS].store(json_int(body, "arg"));
        set_mode_idx = IDX_ABS;
    } else if (!strcmp(method, "setFloorMode")) {
        g_mode[IDX_FLOOR].store(json_int(body, "arg"));
        set_mode_idx = IDX_FLOOR;
    } else if (!strcmp(method, "setRandomOverride")) {
        g_random_override.store(json_bool(body, "enabled"), std::memory_order_release);
        g_random_value.store(json_double(body, "value"), std::memory_order_release);
        set_mode_idx = IDX_RANDOM;
    } else if (!strcmp(method, "resetCounters")) {
        for (int i = 0; i < N_METHODS; i++)
            g_calls[i].store(0, std::memory_order_release);
    } else {
        snprintf(reply, rcap, "{\"error\":\"unknown\"}");
        return;
    }

    if (set_mode_idx >= 0) set_active_stub(set_mode_idx);
    snprintf(reply, rcap, "{\"ok\":true}");
}

static void handle_request(int fd) {
    char buf[8192] = {};
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return;
    buf[n] = 0;
    char method[16] = {}, path[256] = {};
    sscanf(buf, "%15s %255s", method, path);

    if (!strcmp(method, "OPTIONS")) {
        http_respond(fd, 204, "text/plain", nullptr, 0);
        return;
    }
    if (!strcmp(path, "/status")) {
        char json[512];
        build_status_json(json, sizeof(json));
        http_respond(fd, 200, "application/json", json, strlen(json));
        return;
    }
    if (!strcmp(path, "/control") && !strcmp(method, "POST")) {
        const char* body = strstr(buf, "\r\n\r\n");
        body = body ? body + 4 : "";
        char reply[256];
        handle_control(body, reply, sizeof(reply));
        http_respond(fd, 200, "application/json", reply, strlen(reply));
        return;
    }
    if (!strcmp(path, "/") || !strcmp(path, "/index.html")) {
        const char* html = get_index_html();
        http_respond(fd, 200, "text/html; charset=utf-8", html, strlen(html));
        return;
    }
    const char* e = "Not found";
    http_respond(fd, 404, "text/plain", e, strlen(e));
}

// Port is passed in as the thread argument, captured at Agent_OnLoad time.
// Never read the g_http_port global here: with a double dlopen (macOS caches
// by path, so one shared image), the second Agent_OnLoad would overwrite the
// global before the first server thread reached the bind — a lost-bind race.
static void* http_server_thread(void* arg) {
    const int my_port = (int)(intptr_t)arg;
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        perror("socket");
        return nullptr;
    }
    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)my_port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(sock, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(sock);
        return nullptr;
    }
    listen(sock, 16);
    fprintf(stderr, "math_live: HTTP server on http://localhost:%d\n", g_http_port);
    while (g_http_running.load()) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        timeval tv{1, 0};
        if (select(sock + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;
        int cli = accept(sock, nullptr, nullptr);
        if (cli < 0) continue;
        handle_request(cli);
        close(cli);
    }
    close(sock);
    return nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI callbacks
// ─────────────────────────────────────────────────────────────────────────────
static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* env, jthread, jclass klass) {
    char* sig = nullptr;
    g_jvmti->GetClassSignature(klass, &sig, nullptr);
    if (!sig) return;
    bool is_math = strcmp(sig, "Ljava/lang/Math;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (is_math) {
        fprintf(stderr, "math_live: java.lang.Math prepared — installing patches\n");
        install_patches(env);
    }
}
static void JNICALL on_vm_init(jvmtiEnv*, JNIEnv* env, jthread) {
    install_patches(env);
}
static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_http_running.store(false);
    for (int i = 0; i < N_METHODS; i++)
        unpatch_method(i);
    long long total = 0;
    for (int i = 0; i < N_METHODS; i++)
        total += g_calls[i].load();
    fprintf(stderr, "math_live: VMDeath — %lld total calls intercepted\n", total);
}

// ─────────────────────────────────────────────────────────────────────────────
// Agent entry
// ─────────────────────────────────────────────────────────────────────────────
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    fprintf(stderr, "math_live: agent loaded (pid=%d)\n", (int)getpid());

#if !defined(__aarch64__)
    fprintf(stderr, "math_live: aarch64-only agent — disabled on this arch (needs x86_64 stubs)\n");
    return 0; // load succeeds but does nothing, to avoid crashing the JVM
#endif

    if (options && strncmp(options, "port=", 5) == 0) {
        int p = atoi(options + 5);
        // Reject non-numeric / out-of-range ports (atoi maps "abc"→0, and
        // >65535 or negative values wrap through htons(uint16_t)). Fall back
        // to the default rather than silently binding a wrong/ephemeral port.
        if (p >= 1 && p <= 65535) {
            g_http_port = p;
        } else {
            fprintf(stderr, "math_live: invalid port '%s' — keeping default %d\n", options + 5,
                    g_http_port);
        }
    }

    // Step 1: Read Method field offsets from gHotSpotVMStructs
    if (!read_vm_structs()) return JNI_ERR;

    // Step 2: Locate Method::checked_resolve_jmethod_id private symbol
    g_resolve_jmethod_id = (resolve_fn_t)hp::find_fn_by_demangled(
        HP_FN_ARGS(Method, checked_resolve_jmethod_id, _jmethodID*));
    if (!g_resolve_jmethod_id) {
        fprintf(stderr, "math_live: cannot find checked_resolve_jmethod_id\n");
        return JNI_ERR;
    }

    // Step 3: JVMTI setup (only ClassPrepare + VMInit + VMDeath — no debugger caps)
    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) return JNI_ERR;

    jvmtiCapabilities caps{};
    caps.can_generate_all_class_hook_events = 1;
    if (g_jvmti->AddCapabilities(&caps) != JVMTI_ERROR_NONE) {
        fprintf(stderr, "math_live: AddCapabilities failed\n");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.VMInit = on_vm_init;
    cbs.VMDeath = on_vm_death;
    cbs.ClassPrepare = on_class_prepare;
    if (!hp::setup_events(g_jvmti, "math_live", cbs,
                          {JVMTI_EVENT_VM_INIT, JVMTI_EVENT_VM_DEATH, JVMTI_EVENT_CLASS_PREPARE}))
        return JNI_ERR;

    // Step 4: Start HTTP server
    g_http_running.store(true);
    pthread_create(&g_http_thread, nullptr, http_server_thread, (void*)(intptr_t)g_http_port);

    return JNI_OK;
}

// ─────────────────────────────────────────────────────────────────────────────
// Embedded HTML browser UI
// ─────────────────────────────────────────────────────────────────────────────
static const char* get_index_html() {
    static const char html[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>math-live — vtable patch visualiser</title>
<script src="https://unpkg.com/alpinejs@3.13.3/dist/cdn.min.js" defer></script>
<script src="https://d3js.org/d3.v7.min.js"></script>
<style>
:root{--bg:#0f1117;--panel:#1a1d27;--border:#2e3347;--accent:#5b8dee;--red:#e06c75;--green:#56b6c2;--yellow:#e5c07b;--purple:#c678dd;--text:#abb2bf;--bright:#e6e9f0;--mono:'JetBrains Mono','Fira Code',monospace}
*{box-sizing:border-box;margin:0;padding:0}
body{background:var(--bg);color:var(--text);font-family:-apple-system,sans-serif;padding:20px}
h1{color:var(--bright);font-size:1.3rem;margin-bottom:4px}
.subtitle{font-size:.8rem;margin-bottom:20px;opacity:.7}
.badge{display:inline-flex;align-items:center;gap:5px;font-size:.75rem;padding:3px 10px;border-radius:20px;border:1px solid}
.badge.live{border-color:var(--green);color:var(--green)}
.badge.dead{border-color:var(--red);color:var(--red)}
.dot{width:7px;height:7px;border-radius:50%;background:currentColor}
.badge.live .dot{animation:pulse 1.5s infinite}
@keyframes pulse{0%,100%{opacity:1}50%{opacity:.3}}
.layout{display:grid;grid-template-columns:1fr 1fr;gap:20px;margin-top:20px}
@media(max-width:900px){.layout{grid-template-columns:1fr}}
.panel{background:var(--panel);border:1px solid var(--border);border-radius:8px;padding:16px}
.panel-title{font-size:.7rem;text-transform:uppercase;letter-spacing:.1em;color:var(--accent);margin-bottom:14px}
.method-card{border:1px solid var(--border);border-radius:6px;padding:10px 12px;margin-bottom:10px;transition:border-color .3s}
.method-card.mode-zero{border-color:var(--yellow)}.method-card.mode-swap{border-color:var(--red)}
.method-header{display:flex;align-items:center;justify-content:space-between;margin-bottom:6px}
.method-name{font-family:var(--mono);font-size:.85rem;color:var(--bright);font-weight:600}
.method-sig{font-family:var(--mono);font-size:.72rem;color:#555d73;margin-top:1px}
.call-count{font-family:var(--mono);font-size:.85rem;font-weight:700;color:var(--yellow);min-width:60px;text-align:right;transition:all .15s}
.call-count.flash{color:#fff;text-shadow:0 0 8px var(--yellow)}
.mode-badge{font-size:.68rem;padding:2px 8px;border-radius:3px;font-family:var(--mono)}
.mode-badge.normal{background:#22273a;color:var(--green)}.mode-badge.zero{background:#2a2200;color:var(--yellow)}.mode-badge.swap{background:#2a1e1e;color:var(--red)}
select,input[type=number],input[type=range]{background:#22273a;border:1px solid var(--border);border-radius:4px;color:var(--bright);padding:5px 8px;font-size:.8rem;width:100%;margin-top:4px;font-family:var(--mono)}
.ctrl-row{margin-bottom:12px}.ctrl-label{font-size:.75rem;color:var(--text);margin-bottom:3px}
button{background:#252836;border:1px solid var(--border);border-radius:5px;color:var(--bright);padding:6px 14px;cursor:pointer;font-size:.8rem;transition:all .2s}
button:hover{background:var(--accent);border-color:var(--accent);color:#fff}
button.danger{border-color:var(--red)}button.danger:hover{background:var(--red)}
.toggle-btn{padding:5px 12px;font-size:.75rem}.toggle-btn.on{background:var(--accent);border-color:var(--accent);color:#fff}
#vtable-svg{width:100%;overflow:visible;margin-top:8px}
.vtable-explain{font-size:.78rem;line-height:1.6;color:var(--text);margin-bottom:10px}
.vtable-explain code{background:#22273a;padding:1px 5px;border-radius:3px;font-family:var(--mono);font-size:.75em;color:var(--yellow)}
.log-panel{margin-top:20px}.log-area{background:#0d0f18;border:1px solid var(--border);border-radius:6px;padding:10px;height:140px;overflow-y:auto;font-family:var(--mono);font-size:.75rem}
.log-line{padding:1px 0;color:var(--text)}.log-line .ts{color:#555d73}.log-line .ev{color:var(--accent)}.log-line .change{color:var(--yellow)}
</style>
</head>
<body x-data="app()" x-init="init()">
<div style="display:flex;align-items:center;gap:12px;flex-wrap:wrap">
  <h1>math-live</h1>
  <span class="badge" :class="connected?'live':'dead'"><span class="dot"></span><span x-text="connected?'LIVE':'DISCONNECTED'"></span></span>
  <span style="font-size:.75rem;color:#555d73" x-show="connected">polling 500ms · Method* surgery via gHotSpotVMStructs</span>
</div>
<p class="subtitle">Live Method entry-point patch visualiser — no debugger APIs, pure Method* surgery</p>
<div class="layout">
  <div>
    <div class="panel">
      <div class="panel-title">Intercepted methods</div>
      <template x-for="m in methods" :key="m.key">
        <div class="method-card" :class="cardClass(m)">
          <div class="method-header">
            <div><div class="method-name" x-text="m.label"></div><div class="method-sig" x-text="m.sig"></div></div>
            <div style="text-align:right">
              <div class="call-count" :id="'cnt-'+m.key" x-text="m.calls.toLocaleString()"></div>
              <div style="margin-top:4px"><span class="mode-badge" :class="modeBadgeClass(m)" x-text="modeLabel(m)"></span></div>
            </div>
          </div>
        </div>
      </template>
      <button class="danger" style="width:100%;margin-top:6px" @click="resetCounters()">↺ Reset counters</button>
    </div>
    <div class="panel" style="margin-top:20px">
      <div class="panel-title">How it works</div>
      <p class="vtable-explain">
        This agent reads <code>gHotSpotVMStructs</code> to find the byte offset of
        <code>Method::_from_interpreted_entry</code>, then locates each target
        <code>Method*</code> via <code>checked_resolve_jmethod_id</code> (private libjvm symbol).<br><br>
        For each method, an aarch64 machine-code stub is written into an
        <code>mmap(RWX)</code> page. The stub reads args from the Java expression stack
        (<code>r20/esp</code>), computes the patched result, restores the caller's SP
        (<code>r19</code>), and returns — matching the interpreter entry ABI exactly.<br><br>
        Switching modes atomically swaps the <code>_from_interpreted_entry</code> pointer
        to a different pre-compiled stub in the same page.
      </p>
      <svg id="vtable-svg" height="180"></svg>
    </div>
  </div>
  <div>
    <div class="panel">
      <div class="panel-title">Patch controls</div>
      <div class="ctrl-row"><div class="ctrl-label">Math.min(int a, int b)</div>
        <select x-model.number="ctrl.minMode" @change="setMode('setMinMode',ctrl.minMode)">
          <option value="0">Normal — return min(a,b)</option><option value="1">Always return 0</option><option value="2">⇄ Swapped — return max(a,b)</option>
        </select></div>
      <div class="ctrl-row"><div class="ctrl-label">Math.max(int a, int b)</div>
        <select x-model.number="ctrl.maxMode" @change="setMode('setMaxMode',ctrl.maxMode)">
          <option value="0">Normal — return max(a,b)</option><option value="1">Always return 0</option><option value="2">⇄ Swapped — return min(a,b)</option>
        </select></div>
      <div class="ctrl-row"><div class="ctrl-label">Math.abs(int x)</div>
        <select x-model.number="ctrl.absMode" @change="setMode('setAbsMode',ctrl.absMode)">
          <option value="0">Normal — return |x|</option><option value="1">Always return 0</option>
        </select></div>
      <div class="ctrl-row"><div class="ctrl-label">Math.floor(double x)</div>
        <select x-model.number="ctrl.floorMode" @change="setMode('setFloorMode',ctrl.floorMode)">
          <option value="0">Normal — return ⌊x⌋</option><option value="1">Always return 0.0</option>
        </select></div>
      <hr style="border-color:var(--border);margin:14px 0">
      <div class="ctrl-row">
        <div class="ctrl-label" style="display:flex;align-items:center;justify-content:space-between">
          <span>Math.random()</span>
          <button class="toggle-btn" :class="ctrl.randomOverride?'on':''" @click="ctrl.randomOverride=!ctrl.randomOverride;sendRandomOverride()">
            <span x-text="ctrl.randomOverride?'⚡ Override ON':'Override OFF'"></span>
          </button>
        </div>
        <div x-show="ctrl.randomOverride" style="margin-top:8px">
          <div class="ctrl-label">Fixed value: <span x-text="ctrl.randomValue.toFixed(4)" style="color:var(--yellow)"></span></div>
          <input type="range" min="0" max="1" step="0.01" x-model.number="ctrl.randomValue" @change="sendRandomOverride()">
          <input type="number" min="0" max="1" step="0.01" x-model.number="ctrl.randomValue" @change="sendRandomOverride()" style="margin-top:6px">
        </div>
      </div>
    </div>
    <div class="panel" style="margin-top:20px">
      <div class="panel-title">Try in the REPL</div>
      <div style="font-family:var(--mono);font-size:.78rem;line-height:2;color:var(--text)">
        <div><span style="color:#555d73">&gt;</span> min(3, 7)  <span style="color:#555d73">→ normally 3</span></div>
        <div><span style="color:#555d73">&gt;</span> max(3, 7)  <span style="color:#555d73">→ normally 7</span></div>
        <div><span style="color:#555d73">&gt;</span> abs(-5)    <span style="color:#555d73">→ normally 5</span></div>
        <div><span style="color:#555d73">&gt;</span> floor(3.9) <span style="color:#555d73">→ normally 3</span></div>
        <div><span style="color:#555d73">&gt;</span> random()   <span style="color:#555d73">→ 0.0–1.0</span></div>
      </div>
    </div>
  </div>
</div>
<div class="log-panel"><div class="panel">
  <div class="panel-title" style="display:flex;justify-content:space-between">
    <span>Event log</span><button style="padding:2px 8px;font-size:.7rem" @click="log=[]">clear</button>
  </div>
  <div class="log-area" id="logArea">
    <template x-for="(l,i) in log" :key="i"><div class="log-line" x-html="l"></div></template>
  </div>
</div></div>
<script>
const API='http://localhost:7654';
function app(){return{
  connected:false,
  methods:[
    {key:'min',  label:'Math.min',  sig:'(int a, int b) → int',   calls:0,mode:0},
    {key:'max',  label:'Math.max',  sig:'(int a, int b) → int',   calls:0,mode:0},
    {key:'random',label:'Math.random',sig:'() → double',          calls:0,mode:0,isRandom:true},
    {key:'abs',  label:'Math.abs',  sig:'(int x) → int',          calls:0,mode:0},
    {key:'floor',label:'Math.floor',sig:'(double x) → double',    calls:0,mode:0},
  ],
  ctrl:{minMode:0,maxMode:0,absMode:0,floorMode:0,randomOverride:false,randomValue:0.42},
  log:[],prevCalls:{},
  init(){this.poll();setInterval(()=>this.poll(),500);setTimeout(()=>this.drawDiagram(),300)},
  async poll(){try{const r=await fetch(API+'/status');if(!r.ok)throw 0;const d=await r.json();this.connected=true;this.update(d);}catch{this.connected=false;}},
  update(d){
    const modes={min:d.min_mode,max:d.max_mode,abs:d.abs_mode,floor:d.floor_mode,random:0};
    const calls=d.calls;
    for(const m of this.methods){
      const nc=calls[m.key]??0,oc=this.prevCalls[m.key]??0,delta=nc-oc;
      if(delta>0){this.flash('cnt-'+m.key);this.addLog(`<span class="ts">${ts()}</span> <span class="ev">${m.label}</span> called <span class="change">+${delta}</span> (total ${nc.toLocaleString()})`);}
      m.calls=nc;m.mode=modes[m.key]??0;this.prevCalls[m.key]=nc;
    }
    if(document.activeElement.tagName!=='SELECT'){this.ctrl.minMode=d.min_mode;this.ctrl.maxMode=d.max_mode;this.ctrl.absMode=d.abs_mode;this.ctrl.floorMode=d.floor_mode;}
    this.ctrl.randomOverride=d.random_override;
    if(!document.activeElement.closest('input'))this.ctrl.randomValue=parseFloat(d.random_value.toFixed(4));
    this.updateDiagram(d);
  },
  flash(id){const el=document.getElementById(id);if(!el)return;el.classList.add('flash');setTimeout(()=>el.classList.remove('flash'),300);},
  addLog(msg){this.log.unshift(msg);if(this.log.length>60)this.log.pop();this.$nextTick(()=>{const a=document.getElementById('logArea');if(a)a.scrollTop=0;});},
  cardClass(m){if(m.mode===1)return'method-card mode-zero';if(m.mode===2)return'method-card mode-swap';return'method-card';},
  modeBadgeClass(m){if(m.mode===1)return'mode-badge zero';if(m.mode===2)return'mode-badge swap';return'mode-badge normal';},
  modeLabel(m){if(m.key==='random')return this.ctrl.randomOverride?`fixed ${this.ctrl.randomValue.toFixed(3)}`:'normal';if(m.mode===1)return'always 0';if(m.mode===2)return'swapped';return'normal';},
  async setMode(method,arg){this.addLog(`<span class="ts">${ts()}</span> <span class="change">→ ${method}(${arg})</span>`);await fetch(API+'/control',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({method,arg})});},
  async sendRandomOverride(){await fetch(API+'/control',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({method:'setRandomOverride',enabled:this.ctrl.randomOverride,value:this.ctrl.randomValue})});this.addLog(`<span class="ts">${ts()}</span> <span class="change">→ random override: ${this.ctrl.randomOverride?this.ctrl.randomValue.toFixed(4):'off'}</span>`);},
  async resetCounters(){await fetch(API+'/control',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({method:'resetCounters'})});this.addLog(`<span class="ts">${ts()}</span> <span class="change">counters reset</span>`);},
  drawDiagram(){
    const svg=d3.select('#vtable-svg');
    svg.selectAll('*').remove();
    const W=document.getElementById('vtable-svg').getBoundingClientRect().width||400,H=180;
    svg.attr('viewBox',`0 0 ${W} ${H}`);
    const slotH=26,slotW=200,startX=W/2-slotW/2,startY=10;
    const labels=['min(II)I','max(II)I','random()D','abs(I)I','floor(D)D'];
    const colors={0:'#3a4256',1:'#2a2200',2:'#2a1e1e'};
    const tc={0:'#abb2bf',1:'#e5c07b',2:'#e06c75'};
    svg.append('text').attr('x',startX-70).attr('y',startY+slotH/2+8).attr('fill','#5b8dee').attr('font-size',11).attr('font-family','monospace').text('_from_interp →');
    labels.forEach((name,i)=>{
      const y=startY+i*(slotH+3);
      const mode=i===0?this.ctrl.minMode:i===1?this.ctrl.maxMode:i===3?this.ctrl.absMode:i===4?this.ctrl.floorMode:0;
      const bg=mode===1?colors[1]:mode===2?colors[2]:colors[0];
      const tcol=mode===1?tc[1]:mode===2?tc[2]:tc[0];
      svg.append('rect').attr('x',startX).attr('y',y).attr('width',slotW).attr('height',slotH).attr('rx',3).attr('fill',bg).attr('stroke','#2e3347').attr('stroke-width',1).attr('id','slot-rect-'+i);
      svg.append('text').attr('x',startX+8).attr('y',y+17).attr('fill','#555d73').attr('font-size',10).attr('font-family','monospace').text(`[${i}]`);
      svg.append('text').attr('x',startX+30).attr('y',y+17).attr('fill',tcol).attr('font-size',11).attr('font-family','monospace').attr('id','slot-text-'+i).text(name);
      svg.append('text').attr('x',startX+slotW-6).attr('y',y+17).attr('fill','#e5c07b').attr('font-size',10).attr('font-family','monospace').attr('text-anchor','end').attr('id','slot-cnt-'+i).text(this.methods[i]?.calls??0);
    });
    svg.append('text').attr('x',startX+slotW+8).attr('y',startY+18).attr('fill','#56b6c2').attr('font-size',10).text('← mmap RWX stub');
  },
  updateDiagram(d){
    const modes=[d.min_mode,d.max_mode,0,d.abs_mode,d.floor_mode];
    const colors={0:'#3a4256',1:'#2a2200',2:'#2a1e1e'};
    const tc={0:'#abb2bf',1:'#e5c07b',2:'#e06c75'};
    for(let i=0;i<5;i++){
      const m=modes[i]??0;
      d3.select('#slot-rect-'+i).attr('fill',colors[m]);
      d3.select('#slot-text-'+i).attr('fill',tc[m]);
      d3.select('#slot-cnt-'+i).text(this.methods[i]?.calls??0);
    }
    const rc=d.random_override?'#2e1e3a':'#3a4256';
    d3.select('#slot-rect-2').attr('fill',rc);
    d3.select('#slot-text-2').attr('fill',d.random_override?'#c678dd':'#abb2bf');
  },
};}
function ts(){const n=new Date();return`${String(n.getHours()).padStart(2,'0')}:${String(n.getMinutes()).padStart(2,'0')}:${String(n.getSeconds()).padStart(2,'0')}`;}
</script>
</body>
</html>)HTML";
    return html;
}

extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {
    on_vm_death(nullptr, nullptr); // same cleanup path as VMDeath
}
