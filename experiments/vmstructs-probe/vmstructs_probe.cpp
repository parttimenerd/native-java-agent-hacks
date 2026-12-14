/*
 * vmstructs-probe — print gHotSpotVMStructs entries matching a filter.
 *
 * Read-only helper for finding HotSpot struct field offsets at runtime (the
 * rule-5 way: never hard-code offsets).  Walks the gHotSpotVMStructs table
 * once in Agent_OnLoad and prints every entry whose type or field name
 * contains one of the comma-separated filter substrings (case-insensitive):
 *
 *   java -agentpath:libvmstructs_probe.dylib=Method,_flags -version
 *   VMSTRUCT Method::_i2i_entry offset=56
 *   ...
 *   [hotpatch] vmstructs-probe: matches=42
 *
 * No options (or only a log keyword: quiet/verbose/trace) uses the default
 * filter "HeapDump,DCmd,file,path,output,name".  At most 16 filter tokens are
 * used; extra ones are reported and ignored.  Patches nothing, so there is
 * nothing to revert.
 *
 * Note: the offset column of static fields is 0 (their address lives in a
 * separate column of the table, not printed here).
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/vmstructs.h"

#include <jni.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unistd.h>

static bool contains_ci(const char* haystack, const char* needle) {
    if (!haystack || !needle || !*needle) return false;
    size_t nlen = std::strlen(needle);
    for (const char* p = haystack; *p; ++p) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

extern "C" JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM*, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);

    hp::VMStructLayout layout;
    if (!hp::load_vmstruct_layout(layout)) {
        HP_ERR("vmstructs-probe: failed to load VMStruct metadata");
        return JNI_ERR;
    }
    // Sanity-check the table geometry: a corrupt gHotSpotVMStructs (wrong
    // symbol content, hostile build) makes the scan loop below diverge
    // (stride==0: infinite loop) or read wild memory.
    if (layout.stride < 32 || layout.stride > 4096 || !layout.entries) {
        HP_ERR("vmstructs-probe: implausible VMStruct layout "
               "(entries=%p stride=%zu)",
               (void*)layout.entries, (size_t)layout.stride);
        return JNI_ERR;
    }

    static constexpr int kMaxTokens = 16;
    const bool use_default = !options || !*options || hp::is_log_keyword(options);
    const char* filter = use_default ? "HeapDump,DCmd,file,path,output,name" : options;
    HP_INFO("vmstructs-probe: filter=%s", filter);

    char filter_copy[256];
    std::snprintf(filter_copy, sizeof(filter_copy), "%s", filter);
    char* tokens[kMaxTokens]{};
    int token_count = 0;
    for (char* tok = std::strtok(filter_copy, ","); tok; tok = std::strtok(nullptr, ",")) {
        if (token_count == kMaxTokens) {
            HP_ERR("vmstructs-probe: more than %d filter tokens — ignoring '%s' and later",
                   kMaxTokens, tok);
            break;
        }
        tokens[token_count++] = tok;
    }

    // Hard cap on entries scanned — the loop terminates on a null type/field,
    // so a sane table never comes close; the cap bounds damage if the table
    // is corrupt and lacks a terminator.
    static constexpr long kMaxEntries = 2'000'000;
    int matches = 0;
    for (uintptr_t entry = layout.entries, i = 0;; entry += layout.stride, ++i) {
        if (i >= kMaxEntries) {
            HP_ERR("vmstructs-probe: table exceeded %ld entries — aborting scan", kMaxEntries);
            break;
        }
        const char* type = *(const char**)(entry + layout.type_name_off);
        const char* field = *(const char**)(entry + layout.field_name_off);
        if (!type || !field) break;

        bool matched = false;
        for (int t = 0; t < token_count; ++t) {
            if (contains_ci(type, tokens[t]) || contains_ci(field, tokens[t])) {
                matched = true;
                break;
            }
        }
        if (!matched) continue;

        uint64_t off = *(uint64_t*)(entry + layout.offset_off);
        char buf[512];
        int len = std::snprintf(buf, sizeof(buf), "VMSTRUCT %s::%s offset=%llu\n", type, field,
                                (unsigned long long)off);
        // snprintf returns the would-be length — clamp to what was written.
        size_t n = len > 0 ? std::min((size_t)len, sizeof(buf) - 1) : 0;
        if (n > 0) {
            ssize_t ignored = write(STDERR_FILENO, buf, n);
            (void)ignored;
        }
        ++matches;
    }

    HP_INFO("vmstructs-probe: matches=%d", matches);
    return JNI_OK;
}
// Nothing to revert: this agent only reads VMStruct metadata and prints.
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {}
