/*
 * instr_core.h — discovery + hot-patching engine for instruction-hooks.
 *
 * This is the "what": it resolves the HotSpot template-interpreter dispatch
 * tables, enumerates the per-bytecode codelets, and installs/removes runtime
 * hooks by patching dispatch entries to generated wrapper codelets.
 *
 * It knows nothing about HTTP, JVMTI, or JNI — callers drive it through this
 * API.  The HTTP panel (instr_server) and the agent glue (instruction_hooks)
 * both sit on top of it.
 */
#pragma once

#include <cstdint>

namespace ih {

// ── Lifecycle ────────────────────────────────────────────────────────────────

// Resolve the interpreter symbols and reset counters.  Returns false on an
// unsupported JVM (symbols absent); callers should then stay inert.  Call once,
// after VMInit (the dispatch table is only populated once the interpreter has
// been generated).  log_level is passed explicitly because hp::g_log_level is
// a per-translation-unit static.
bool core_init(int log_level);

// Revert every hook and restore the dispatch tables.  Call on VMDeath.
void revert_all();

// True if runtime hook codegen is available on this architecture (x86_64, aarch64).
// When false, discovery still works but add_print_hook() refuses.
bool hooking_supported();

// ── Discovery ────────────────────────────────────────────────────────────────

int num_codes();                  // number of bytecode values (Bytecodes::_name length)
const char* bc_name(int bc);      // mnemonic, or "?" if unknown/unavailable
int name_to_bc(const char* name); // bytecode number, or -1
void* codelet(int bc);            // live interpreter codelet addr, or nullptr
void discover_dump();             // print the full map to stderr

// ── Hooking ──────────────────────────────────────────────────────────────────
// Custom hook run for every hooked bytecode instead of the default print.  The
// engine always counts first (count() keeps working), then calls fn(bc, state).
// It runs on the interpreter hot path: it must be async-signal-safe (no malloc,
// locks, JNI/JVMTI, or Java allocation) and must not re-enter patched code.
using hook_fn = void (*)(int bc, int state);
void set_hook(hook_fn fn); // nullptr restores the default count + rate-limited print

bool add_print_hook(int bc); // attach the print hook; false if unsupported
void remove_hook(int bc);    // revert one bytecode
bool is_hooked(int bc);
uint64_t count(int bc); // times the bytecode has fired while hooked

} // namespace ih
