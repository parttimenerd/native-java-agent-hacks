#pragma once

#include "hotpatch.h"
#include "vmstructs.h"

#include <jni.h>

#include <cstring>

namespace hp {

struct MethodEntryOffsets {
    int i2i_entry = -1;
    int from_interpreted_entry = -1;
};

using resolve_jmethod_id_fn = void* (*)(void* /*jmethodID*/);

// Candidates for the jmethodID -> Method* resolver, tried in order:
//
//   Method::checked_resolve_jmethod_id  — asserts validity, preferred.
//   Method::resolve_jmethod_id          — unchecked fallback.
//
// Each appears twice: once with the macOS/Darwin double-underscore prefix
// (__ZN...) and once with the Linux single-underscore prefix (_ZN...) —
// the two forms are NOT interchangeable probes (see the HP_MANGLE rule-9
// note in hotpatch.h), so both are kept.
//
// Known gaps:
//   temurin 21 Linux — neither symbol is exported from libjvm.so.
//   The function exists in the JDK source but the build strips or hides it.
//   find_resolve_jmethod_id() returns nullptr on those builds; callers must
//   treat that as a graceful skip, not a fatal error.
// Method::checked_resolve_jmethod_id(jmethodID), Mach-O form:
HP_MANGLE(checked_resolve_jmethod_id_macho,
          "__ZN6Method26checked_resolve_jmethod_idEP10_jmethodID");
// Method::checked_resolve_jmethod_id(jmethodID), ELF form:
HP_MANGLE(checked_resolve_jmethod_id_elf, "_ZN6Method26checked_resolve_jmethod_idEP10_jmethodID");
// Method::resolve_jmethod_id(jmethodID), Mach-O form:
HP_MANGLE(resolve_jmethod_id_macho, "__ZN6Method19resolve_jmethod_idEP10_jmethodID");
// Method::resolve_jmethod_id(jmethodID), ELF form:
HP_MANGLE(resolve_jmethod_id_elf, "_ZN6Method19resolve_jmethod_idEP10_jmethodID");

inline const char* const* resolve_jmethod_id_symbol_candidates(size_t& count) {
    static constexpr const char* kResolverSymbols[] = {
        checked_resolve_jmethod_id_macho,
        checked_resolve_jmethod_id_elf,
        resolve_jmethod_id_macho,
        resolve_jmethod_id_elf,
    };
    count = sizeof(kResolverSymbols) / sizeof(kResolverSymbols[0]);
    return kResolverSymbols;
}

inline bool read_method_entry_offsets(MethodEntryOffsets& out) {
    VMStructLayout layout;
    if (!load_vmstruct_layout(layout)) {
        HP_ERR("method_entry_patch: failed to load VMStruct metadata");
        return false;
    }

    bool found_i2i = find_vmstruct_offset(layout, "Method", "_i2i_entry", out.i2i_entry);
    bool found_interp = find_vmstruct_offset(layout, "Method", "_from_interpreted_entry",
                                             out.from_interpreted_entry);

    if (!found_i2i || !found_interp) {
        HP_ERR("method_entry_patch: missing Method offsets (_i2i=%d _from_interp=%d)",
               out.i2i_entry, out.from_interpreted_entry);
        return false;
    }
    return true;
}

// find_resolve_jmethod_id()
//
// Resolves jmethodID → Method* across JDK versions:
//   JDK <= 25: jmethodID is Method** (double-pointer); resolver dereferences once.
//   JDK >= 26: jmethodID is an opaque JmethodIDTable handle; a dedicated resolver
//              function (Method::checked_resolve_jmethod_id or resolve_jmethod_id)
//              must be used instead of the double-pointer trick.
//
// Strategy: probe mangled names first (fast, works on the verified JDK), then
// fall back to demangled-name scan (finds the symbol on JDKs where the mangling
// differs, e.g. because a class was renamed in JDK 26+).
inline resolve_jmethod_id_fn find_resolve_jmethod_id() {
    // 1. Mangled-name probe (macOS Mach-O + Linux ELF forms).
    size_t candidate_count = 0;
    const char* const* candidates = resolve_jmethod_id_symbol_candidates(candidate_count);
    for (size_t i = 0; i < candidate_count; i++) {
        if (void* addr = find_symbol("libjvm", candidates[i])) {
            return reinterpret_cast<resolve_jmethod_id_fn>(addr);
        }
    }
    // 2. Demangled-name fallback: handles JDK variants where the class holding
    //    this method was renamed or reorganised (e.g. JDK 26 JmethodIDTable).
    if (void* addr =
            find_fn_by_demangled(HP_FN_ARGS(Method, checked_resolve_jmethod_id, _jmethodID*))) {
        return reinterpret_cast<resolve_jmethod_id_fn>(addr);
    }
    if (void* addr = find_fn_by_demangled(HP_FN_ARGS(Method, resolve_jmethod_id, _jmethodID*))) {
        return reinterpret_cast<resolve_jmethod_id_fn>(addr);
    }
    return nullptr;
}

struct MethodEntryPatch {
    void* method_ptr = nullptr;
    void* orig_i2i = nullptr;
    void* orig_from_interpreted = nullptr;
    bool active = false;

    bool apply(jmethodID method_id, const MethodEntryOffsets& offsets,
               resolve_jmethod_id_fn resolver, void* replacement_entry) {
        if (!method_id || !resolver || !replacement_entry || offsets.i2i_entry < 0 ||
            offsets.from_interpreted_entry < 0) {
            HP_ERR("method_entry_patch: invalid apply arguments");
            return false;
        }
        if (active) revert(offsets);

        method_ptr = resolver((void*)method_id);
        if (!method_ptr) {
            HP_ERR("method_entry_patch: checked_resolve_jmethod_id returned null");
            return false;
        }

        auto* i2i_slot = (void**)((char*)method_ptr + offsets.i2i_entry);
        auto* interp_slot = (void**)((char*)method_ptr + offsets.from_interpreted_entry);
        orig_i2i = *i2i_slot;
        orig_from_interpreted = *interp_slot;

        write_ptr_atomic(i2i_slot, replacement_entry);
        write_ptr_atomic(interp_slot, replacement_entry);
        active = true;
        return true;
    }

    void revert(const MethodEntryOffsets& offsets) {
        if (!active || !method_ptr) return;
        auto* i2i_slot = (void**)((char*)method_ptr + offsets.i2i_entry);
        auto* interp_slot = (void**)((char*)method_ptr + offsets.from_interpreted_entry);
        write_ptr_atomic(i2i_slot, orig_i2i);
        write_ptr_atomic(interp_slot, orig_from_interpreted);
        method_ptr = nullptr;
        orig_i2i = nullptr;
        orig_from_interpreted = nullptr;
        active = false;
    }
};

// ── Method::_flags offset ───────────────────────────────────────────────────
//
// Method::_flags (MethodFlags, a single u4 `_status`) is NOT exported in
// gHotSpotVMStructs, but all its neighbours are. In every JDK 21..26 layout it
// is the u4 directly after the later of _access_flags / _vtable_index and
// directly before the u2 _intrinsic_id:
//
//   JDK 21..24: ... _access_flags, _vtable_index, _flags, _intrinsic_id ...
//   JDK 25/26 : ... _vtable_index, _access_flags, _flags, _intrinsic_id ...
//   (order of the first two differs; the two derivations below must agree)
//
// Two independent derivations must agree (fail closed otherwise):
//   (a) _intrinsic_id - 4
//   (b) max(_access_flags, _vtable_index) + 4
// This is a pure structural derivation: unlike diffing memory around a call to
// Method::set_not_compilable it has no side effects on any Method and needs no
// live Method*, so it is checked once at load time. (A diff-based probe would
// only re-confirm the same offset at the cost of mutating a method, so it was
// dropped.) Returns the offset, or -1 (and logs) when the layout does not hold;
// callers must then leave Method::_flags alone.
inline int derive_method_flags_offset_from(int access_flags, int vtable_index, int intrinsic_id,
                                           const char* who = "hotpatch") {
    if (access_flags < 0 || vtable_index < 0 || intrinsic_id < 4) {
        HP_ERR("%s: Method::_flags not derivable (_access_flags=%d _vtable_index=%d "
               "_intrinsic_id=%d) — leaving Method::_flags alone",
               who, access_flags, vtable_index, intrinsic_id);
        return -1;
    }
    const int from_intrinsic = intrinsic_id - 4;
    const int from_prev = (access_flags > vtable_index ? access_flags : vtable_index) + 4;
    if (from_intrinsic != from_prev || (from_intrinsic & 3) != 0) {
        HP_ERR("%s: unexpected Method layout (_access_flags=%d _vtable_index=%d "
               "_intrinsic_id=%d) — leaving Method::_flags alone",
               who, access_flags, vtable_index, intrinsic_id);
        return -1;
    }
    return from_intrinsic;
}

// Reads the three neighbours from gHotSpotVMStructs and derives the offset.
inline int find_method_flags_offset(const char* who = "hotpatch") {
    VMStructLayout layout;
    int access = -1, vtable_index = -1, intrinsic = -1;
    if (!load_vmstruct_layout(layout) ||
        !find_vmstruct_offset(layout, "Method", "_access_flags", access) ||
        !find_vmstruct_offset(layout, "Method", "_vtable_index", vtable_index) ||
        !find_vmstruct_offset(layout, "Method", "_intrinsic_id", intrinsic)) {
        HP_ERR("%s: Method layout fields missing from gHotSpotVMStructs — leaving "
               "Method::_flags alone",
               who);
        return -1;
    }
    return derive_method_flags_offset_from(access, vtable_index, intrinsic, who);
}

} // namespace hp