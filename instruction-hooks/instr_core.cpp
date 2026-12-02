/*
 * instr_core.cpp — discovery + hot-patching engine (see instr_core.h).
 *
 * HotSpot's interpreter is a *template interpreter*: at startup it generates a
 * machine-code "codelet" for every bytecode and stores their entry points in a
 * DispatchTable indexed [tos_state][bytecode].  The inner loop dispatches each
 * bytecode by jumping through this table.  We:
 *
 *   DISCOVER — read TemplateInterpreter::_normal_table to list every
 *     bytecode -> codelet address (+ Bytecodes::_name for the mnemonic).
 *   PATCH    — overwrite a dispatch-table entry so a bytecode runs different
 *     generated code.  The tables live in writable .bss — no mprotect needed.
 *   HOOK     — generate a wrapper codelet (save regs -> call ih_dispatch ->
 *     restore -> jmp original) and point the dispatch entry at it.
 *
 * We patch _normal_table (persistence) and _active_table (immediate effect) but
 * NOT _safept_table, so we never interfere with the interpreter's safepoint
 * path.  The hook trampoline (ih_dispatch) is leaf / async-signal-safe.
 *
 * Verified on: OpenJDK 25 (Temurin 25.0.1) Linux x86_64.
 */

#include "instr_core.h"
#include "../hotpatch/hotpatch.h"

#include <cstdio>
#include <cstring>
#include <cstdint>
#include <atomic>
#include <initializer_list>
#include <ctime>
#include <unistd.h>
#include <pthread.h>

// ── HotSpot DispatchTable geometry (stable on modern HotSpot lol) ────────────────
// Not readable from gHotSpotVMStructs/IntConstants (TosState and the tables are
// not exported there), so these are expectations that resolve_symbols() verifies
// against the ELF symbol sizes of the live tables and refuses to hook on mismatch.
static constexpr int NUM_STATES = 10; // TosState: btos..vtos (number_of_states)
static constexpr int VTOS = 9; // TosState::vtos, the last state: nothing cached in a register
static constexpr int DT_LENGTH = 256; // one entry per possible bytecode value
static_assert(VTOS == NUM_STATES - 1, "vtos is the last TosState");
// Used only when the symbol size is unavailable (macOS): safe lower bound for _name[].
static constexpr int FALLBACK_NUM_CODES = 234;

// Resolved by core_init()#

// clang-format off
//HotSpot memory                                   agent pointer
//───────────────────────────────────────────      ─────────────────
//_normal_table  [10][256] addresses   ◄────────   g_normal_table
//_safept_table  [10][256] addresses               (none: never touched)
//_active_table  [10][256] addresses   ◄────────   g_active_table
//Bytecodes::_name[]  "nop","aconst_null",…  ◄──   g_bytecode_name
// clang-format on
static void** g_normal_table = nullptr;        // &_table[0][0] of _normal_table
static void** g_active_table = nullptr;        // the table generated code reads
static const char** g_bytecode_name = nullptr; // Bytecodes::_name[]
static int g_num_codes = FALLBACK_NUM_CODES;   // sizeof(_name)/sizeof(char*) once known
static bool g_layout_ok = false;               // table sizes verified against NUM_STATES*DT_LENGTH

// Per-bytecode fire counters + print-hook enable flags (read from the hot path)
// One cache line per bytecode so count / print flag / last print time stay together.
struct alignas(64) BcStat {
    std::atomic<uint64_t> count;
    std::atomic<long> last_print_ms;
    std::atomic<int> print;
};
static BcStat g_stat[DT_LENGTH];

// Optional custom hook (ih::set_hook); nullptr = default count + rate-limited print.
static std::atomic<ih::hook_fn> g_custom_hook{nullptr};

static inline void** table_row(void** base, int state) {
    return base + state * DT_LENGTH;
}
static inline void* read_entry(void** base, int state, int bc) {
    return base[state * DT_LENGTH + bc];
}

// Name lookup used by the hot path and diagnostics.
static const char* name_of(int bc) {
    if (g_bytecode_name && bc >= 0 && bc < g_num_codes) {
        const char* n = g_bytecode_name[bc];
        if (n) return n;
    }
    return "?";
}

// ── The C hook trampoline (called by every wrapper codelet) ──────────────────
// bc is the opcode (which kind of instruction ran, not which instruction in which method)
// state tells us whether the top of the operant stack is cached in a register and its type
// (rax = int/long/ref, xmm0 = float/double, vtos = nothing cached, not an empty stack).
extern "C" void ih_dispatch(uint64_t bc, uint64_t state) {
    int b = (int)(bc & 0xff); // opcodes including  HotSpot-internal opcodes e.g. fast_igetfield
    g_stat[b].count.fetch_add(1, std::memory_order_relaxed);
    if (ih::hook_fn fn = g_custom_hook.load(std::memory_order_relaxed)) {
        fn(b, (int)state);
        return;
    }
    if (g_stat[b].print.load(std::memory_order_relaxed)) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        long now = (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        long prev = g_stat[b].last_print_ms.load(std::memory_order_relaxed);
        if (now - prev >= 200 &&
            g_stat[b].last_print_ms.compare_exchange_strong(prev, now, std::memory_order_relaxed)) {
            char buf[160];
            unsigned long long cnt =
                (unsigned long long)g_stat[b].count.load(std::memory_order_relaxed);
            int n = snprintf(buf, sizeof buf, "[instr-hook] %s executed  (count=%llu, tos=%d)\n",
                             name_of(b), cnt, (int)state);
            if (n >= (int)sizeof buf)
                n = (int)sizeof buf - 1; // snprintf returns the would-be length
            if (n > 0) {
                ssize_t w = write(2, buf, (size_t)n);
                (void)w;
            }
        }
    }
}

// ── Per-bytecode hook bookkeeping (individually removable) ───────────────────
struct BcHook {
    bool patched = false;
    void* page = nullptr;      // never unmapped while the JVM runs (see remove_dispatch)
    void* wrapper[NUM_STATES]; // wrapper address per patched state index k
    int nstates = 0;
    int states[NUM_STATES];
    void* orig_normal[NUM_STATES];
};
static BcHook g_bc[DT_LENGTH];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

// ── Wrapper codelet code generation ──────────────────────────────────────────
namespace {

// clang-format off
struct Emit {
    uint8_t* p; uint8_t* start;
    explicit Emit(void* out) : p((uint8_t*)out), start((uint8_t*)out) {}
    void b(uint8_t v) { *p++ = v; } //writes 1 byte *p++ means *(p++) and p++ is a post-increment
    void bytes(std::initializer_list<uint8_t> vs) { for (uint8_t v : vs) b(v); } //writes x bytes
    void u32(uint32_t v) { memcpy(p, &v, 4); p += 4; } //writes a 4-byte number memcpy is used because p is usually not aligned, a (uint32_t*) cast store would be UB.
    void u64(uint64_t v) { memcpy(p, &v, 8); p += 8; } //writes a 8-byte number
    int  len() const { return (int)(p - start); }
};
// clang-format on

#if defined(__x86_64__)
// This generates the trampoline
// clang-format off
static int build_wrapper(void* out, int bc, int state, void* orig) {
    Emit e(out);
    e.b(0x9C);                                   // pushfq copies flags to the stack they are poped with popfq again.
    e.bytes({0x50,0x51,0x52,0x53,0x55,0x56,0x57});          // push rax,rcx,rdx,rbx,rbp,rsi,rdi safe register stuff to the stack
    for (uint8_t r = 0x50; r <= 0x57; r++) e.bytes({0x41, r}); // push r8..r15 safe register stuff to the stack
    e.bytes({0x48,0x83,0xEC,0x10});              // sub rsp,16, makes room for xmm0 (there is no push for xmm registers)
                                                 //0x48-> this is a 64 bit operation,     rsp -> register for the top of the stack pointer
                                                 //0x83 -> is the opcode, 0xEC is the ModRM 0xEC = 11  101  100        | 11-> a register, 101 -> operation 5 == SUB 100 -> register number 4 == rsp
                                                 //0x10 -> the number 16
    e.bytes({0xF3,0x0F,0x7F,0x04,0x24});         // movdqu [rsp],xmm0   xmm0 may be in use and need to be safed the preivews instruction made space for it now we move it
    e.bytes({0x48,0x89,0xE3});                   // mov rbx,rsp    rbx was already pushed and is callee saved so we can store rsp, rsp needs to be changed see next
    e.bytes({0x48,0x83,0xE4,0xF0});              // and rsp,-16 round down to the nearest multiple of 16  C code requires the stack pointer to be a multiple of 16 when it's called, or some of its instructions crash
    e.b(0xBF); e.u32((uint32_t)bc);              // mov edi, bc   This writes bc into the register edi -> Linux C convention says the first argument goes in rdi
    e.b(0xBE); e.u32((uint32_t)state);           // mov esi, state  This writes state into esi for the second arg
    e.bytes({0x48,0xB8}); e.u64((uint64_t)(void*)&ih_dispatch); // movabs rax,&ih_dispatch
    e.bytes({0xFF,0xD0});                        // call rax
    e.bytes({0x48,0x89,0xDC});                   // mov rsp,rbx start cleanup and move everything back
    e.bytes({0xF3,0x0F,0x6F,0x04,0x24});         // movdqu xmm0,[rsp]
    e.bytes({0x48,0x83,0xC4,0x10});              // add rsp,16
    for (int r = 0x5F; r >= 0x58; r--) e.bytes({0x41,(uint8_t)r}); // pop r15..r8
    e.bytes({0x5F,0x5E,0x5D,0x5B,0x5A,0x59,0x58});          // pop rdi,rsi,rbp,rbx,rdx,rcx,rax
    e.b(0x9D);                                   // popfq
    e.bytes({0xFF,0x25,0x00,0x00,0x00,0x00});    // jmp [rip+0]
    e.u64((uint64_t)orig);                       // .quad orig
    return e.len();
}
// clang-format on
static constexpr int WRAPPER_MAX = 128; // wrapper slot size in the exec page
static constexpr int IH_PAGE_SIZE = 4096;
static_assert(NUM_STATES * WRAPPER_MAX <= IH_PAGE_SIZE,
              "all state wrappers must fit in one exec page");
#else
// Hook codegen is only verified on x86_64.  A correct aarch64 wrapper (stp/ldp
// x0..x30 + q0, sp-align, blr, br) needs validation on real Apple Silicon and
// is a TODO — until then discovery works everywhere but hooking refuses rather
// than run unverified code on the interpreter's hottest path.
static int build_wrapper(void*, int, int, void*) {
    return 0;
}
static constexpr int WRAPPER_MAX = 0;
static constexpr int IH_PAGE_SIZE = 4096;
#endif

} // namespace

// ── Dispatch-table patch / restore for one bytecode (call under g_lock) ──────

// Generate one wrapper per populated tos-state into the (still RW) page.  Touches only `h`, never
// the live tables, so a failure here needs no unwinding beyond releasing the page.
static bool generate_wrappers(int bc, uint8_t* page, BcHook& h) {
    h.nstates = 0;
    for (int state = 0; state < NUM_STATES;
         state++) { // Go over all 10 states, states with an empty cell are skipped
        void* orig_n = read_entry(g_normal_table, state, bc);
        if (!orig_n) continue;
        void* wrapper = page + h.nstates * WRAPPER_MAX;
        int n = build_wrapper(wrapper, bc, state, orig_n);
        if (n <= 0 || n > WRAPPER_MAX) {
            HP_ERR("wrapper for bytecode %d state %d is %d bytes (max %d)", bc, state, n,
                   WRAPPER_MAX);
            return false;
        }
        int k = h.nstates++;
        h.states[k] = state;
        h.wrapper[k] = wrapper;
        h.orig_normal[k] = orig_n;
    }
    if (h.nstates == 0) {
        HP_ERR("bytecode %d has no populated tos-states", bc);
        return false;
    }
    return true;
}

// Point both tables at the (sealed, executable) wrappers and mark the bytecode hooked.
static void publish_wrappers(int bc, BcHook& h) {
    for (int k = 0; k < h.nstates; k++) {
        int state = h.states[k];
        // active = immediate effect; normal = persist across safepoint copy-back.
        // 8-byte aligned pointer stores are atomic; _safept_table untouched.
        table_row(g_active_table, state)[bc] = h.wrapper[k];
        table_row(g_normal_table, state)[bc] = h.wrapper[k];
    }
    h.patched = true;
    HP_FULL_BARRIER();
}

static bool install_dispatch(int bc) {
    if (WRAPPER_MAX == 0) {
        HP_ERR("hook codegen unsupported on this arch");
        return false;
    }
    if (!g_layout_ok) {
        HP_ERR("dispatch table layout not verified — refusing to hook");
        return false;
    }
    BcHook& h = g_bc[bc];
    if (h.patched) return true;

    if (!h.page) { // first hook of this bytecode; a re-hook after unhook reuses the retained RX
                   // page as-is
        // Memory for the tampoline writtin in build_wrapper
        void* page =
            hp::exec_page_alloc(IH_PAGE_SIZE); // RW; flipped to RX once all wrappers are written
        if (!page) {
            HP_ERR("exec page alloc failed");
            return false;
        }
        BcHook fresh;
        if (!generate_wrappers(bc, (uint8_t*)page, fresh) ||
            !hp::exec_page_seal(page, IH_PAGE_SIZE)) {
            HP_ERR("could not prepare wrappers for bytecode %d — tables untouched", bc);
            hp::exec_page_free(page, IH_PAGE_SIZE); // never published, safe to release
            return false;
        }
        fresh.page = page;
        h = fresh;
    }
    publish_wrappers(bc, h);
    HP_INFO("hooked bytecode %d (%s) across %d interpreter tos-states", bc, name_of(bc), h.nstates);
    return true;
}

// normal is the source of truth: restore BOTH tables to the saved orig_normal.  A saved
// _active_table entry could be stale (e.g. _safept_table's stub if we hooked mid-safepoint); worst
// case here is one cell skipping the safepoint poll until HotSpot's next normal->active copy.
static void remove_dispatch(int bc) {
    BcHook& h = g_bc[bc];
    if (!h.patched) return;
    for (int k = 0; k < h.nstates; k++) {
        int state = h.states[k];
        table_row(g_normal_table, state)[bc] = h.orig_normal[k];
        table_row(g_active_table, state)[bc] = h.orig_normal[k];
    }
    HP_FULL_BARRIER();
    // Intentionally leak the wrapper page (<= 4 KB per opcode): other interpreter threads may still
    // be inside a wrapper or have read the old table entry, and there is no safe point to free it
    // before exit.
    h.patched = false;
    HP_INFO("unhooked bytecode %d (%s)", bc, name_of(bc));
}

// ── Symbol resolution ────────────────────────────────────────────────────────
//
// The interpreter dispatch tables and Bytecodes::_name are *local* symbols —
// present only in libjvm's .symtab (a stripped libjvm is unsupported), absent
// from the dynamic symbol table, so we resolve them with hp::find_local_symbol,
// which also reports each symbol's size for layout verification.
HP_MANGLE(sym_normal_table,
          "__ZN19TemplateInterpreter13_normal_tableE"); // TemplateInterpreter::_normal_table
HP_MANGLE(sym_active_table,
          "__ZN19TemplateInterpreter13_active_tableE"); // TemplateInterpreter::_active_table
HP_MANGLE(sym_bytecode_name, "__ZN9Bytecodes5_nameE");  // Bytecodes::_name
static bool resolve_symbols() {
    size_t normal_sz = 0, active_sz = 0, name_sz = 0;
    g_layout_ok = false;
    g_num_codes = FALLBACK_NUM_CODES;
    g_normal_table = (void**)hp::find_local_symbol("libjvm", sym_normal_table, &normal_sz);
    g_active_table = (void**)hp::find_local_symbol("libjvm", sym_active_table, &active_sz);
    g_bytecode_name = (const char**)hp::find_local_symbol("libjvm", sym_bytecode_name, &name_sz);
    if (!g_normal_table || !g_active_table) {
        HP_ERR("could not resolve TemplateInterpreter dispatch tables — unsupported JVM build");
        return false;
    }
    const size_t want = (size_t)NUM_STATES * DT_LENGTH * sizeof(void*);
    if (normal_sz == 0 && active_sz == 0) {
        HP_INFO(
            "dispatch table sizes unavailable on this platform — discovery only, hooking disabled");
    } else if (normal_sz != want || active_sz != want) {
        HP_ERR("dispatch table size mismatch (_normal_table=%zu _active_table=%zu, expected %zu = "
               "%d states x %d x %zu) — unsupported JVM build",
               normal_sz, active_sz, want, NUM_STATES, DT_LENGTH, sizeof(void*));
        g_normal_table = g_active_table = nullptr;
        return false;
    } else {
        g_layout_ok = true;
    }
    if (!g_bytecode_name)
        HP_ERR("Bytecodes::_name not found — names will show as '?'");
    else if (name_sz)
        g_num_codes = (int)(name_sz / sizeof(char*) < (size_t)DT_LENGTH ? name_sz / sizeof(char*)
                                                                        : (size_t)DT_LENGTH);
    HP_INFO("resolved dispatch tables: normal=%p active=%p codes=%d%s", (void*)g_normal_table,
            (void*)g_active_table, g_num_codes, g_layout_ok ? "" : " (layout unverified)");
    return true;
}

// ═════════════════════════════════════════════════════════════════════════════
//  Public API (instr_core.h)
// ═════════════════════════════════════════════════════════════════════════════
namespace ih {

bool core_init(int log_level) {
    hp::g_log_level = log_level;
    for (int i = 0; i < DT_LENGTH; i++) {
        g_stat[i].count.store(0);
        g_stat[i].print.store(0);
        g_stat[i].last_print_ms.store(0);
    }
    return resolve_symbols();
}

bool hooking_supported() {
    return WRAPPER_MAX != 0;
}

void set_hook(hook_fn fn) {
    g_custom_hook.store(fn, std::memory_order_relaxed);
}
int num_codes() {
    return g_num_codes;
}

const char* bc_name(int bc) {
    return name_of(bc);
}
int name_to_bc(const char* name) {
    if (!g_bytecode_name || !name) return -1;
    for (int bc = 0; bc < g_num_codes; bc++) {
        const char* n = g_bytecode_name[bc];
        if (n && strcmp(n, name) == 0) return bc;
    }
    return -1;
}
void* codelet(int bc) {
    if (!g_normal_table || bc < 0 || bc >= DT_LENGTH) return nullptr;
    return read_entry(g_normal_table, VTOS, bc);
}
bool has_bytecode(int bc) {
    return codelet(bc) != nullptr;
}
bool is_hooked(int bc) {
    return bc >= 0 && bc < DT_LENGTH && g_bc[bc].patched;
}
uint64_t count(int bc) {
    return (bc >= 0 && bc < DT_LENGTH) ? g_stat[bc].count.load(std::memory_order_relaxed) : 0;
}

bool add_print_hook(int bc) {
    if (!g_normal_table || bc < 0 || bc >= DT_LENGTH) return false;
    pthread_mutex_lock(&g_lock);
    bool ok = install_dispatch(bc);
    if (ok) g_stat[bc].print.store(1, std::memory_order_relaxed);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void remove_hook(int bc) {
    if (bc < 0 || bc >= DT_LENGTH) return;
    pthread_mutex_lock(&g_lock);
    g_stat[bc].print.store(0, std::memory_order_relaxed);
    remove_dispatch(bc);
    pthread_mutex_unlock(&g_lock);
}

void revert_all() {
    pthread_mutex_lock(&g_lock);
    for (int bc = 0; bc < DT_LENGTH; bc++) {
        g_stat[bc].print.store(0, std::memory_order_relaxed);
        remove_dispatch(bc);
    }
    pthread_mutex_unlock(&g_lock);
    HP_INFO("all hooks reverted");
}

void discover_dump() {
    if (!g_normal_table) {
        HP_ERR("dispatch table not resolved");
        return;
    }
    HP_INFO("bytecode -> interpreter codelet (from _normal_table, vtos row)");
    int shown = 0;
    for (int bc = 0; bc < g_num_codes; bc++) {
        void* c = read_entry(g_normal_table, VTOS, bc);
        if (!c) continue;
        fprintf(stderr, "  [%3d] %-20s codelet=%p\n", bc, name_of(bc), c);
        shown++;
    }
    HP_INFO("discovered %d bytecode codelets", shown);
}

} // namespace ih
