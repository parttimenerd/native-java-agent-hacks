#pragma once

#include "hotpatch.h"

#include <cstdint>
#include <cstring>

namespace hp {

struct VMStructLayout {
    uintptr_t entries = 0;
    uint64_t stride = 0;
    uint64_t type_name_off = 0;
    uint64_t field_name_off = 0;
    uint64_t offset_off = 0;
    bool loaded = false;
};

inline bool load_vmstruct_layout(VMStructLayout& out) {
    void* structs_ptr = find_symbol("libjvm", "_gHotSpotVMStructs");
    void* stride_ptr  = find_symbol("libjvm", "_gHotSpotVMStructEntryArrayStride");
    void* type_off_p  = find_symbol("libjvm", "_gHotSpotVMStructEntryTypeNameOffset");
    void* fld_off_p   = find_symbol("libjvm", "_gHotSpotVMStructEntryFieldNameOffset");
    void* off_off_p   = find_symbol("libjvm", "_gHotSpotVMStructEntryOffsetOffset");

    if (!structs_ptr || !stride_ptr || !type_off_p || !fld_off_p || !off_off_p) {
        HP_ERR("vmstructs: failed to locate gHotSpotVMStructs metadata symbols");
        return false;
    }

    out.entries       = *(uintptr_t*)structs_ptr;
    out.stride        = *(uint64_t*)stride_ptr;
    out.type_name_off = *(uint64_t*)type_off_p;
    out.field_name_off= *(uint64_t*)fld_off_p;
    out.offset_off    = *(uint64_t*)off_off_p;
    out.loaded        = true;
    return true;
}

inline bool find_vmstruct_offset(const VMStructLayout& layout,
                                 const char* type_name,
                                 const char* field_name,
                                 int& out_offset) {
    if (!layout.loaded || !type_name || !field_name) {
        HP_ERR("vmstructs: invalid lookup arguments");
        return false;
    }

    for (uintptr_t entry = layout.entries; ; entry += layout.stride) {
        const char* type  = *(const char**)(entry + layout.type_name_off);
        const char* field = *(const char**)(entry + layout.field_name_off);
        if (!type || !field) break;
        if (std::strcmp(type, type_name) != 0) continue;
        if (std::strcmp(field, field_name) != 0) continue;
        out_offset = (int)(*(uint64_t*)(entry + layout.offset_off));
        return true;
    }

    return false;
}

inline bool find_vmstruct_offset(const char* type_name,
                                 const char* field_name,
                                 int& out_offset) {
    VMStructLayout layout;
    if (!load_vmstruct_layout(layout)) return false;
    return find_vmstruct_offset(layout, type_name, field_name, out_offset);
}

} // namespace hp