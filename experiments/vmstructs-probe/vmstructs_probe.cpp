#include "hotpatch/hotpatch.h"
#include "hotpatch/vmstructs.h"

#include <jni.h>

#include <algorithm>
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

    const char* filter = options && *options ? options : "HeapDump,DCmd,file,path,output,name";
    HP_INFO("vmstructs-probe: filter=%s", filter);

    char filter_copy[256];
    std::snprintf(filter_copy, sizeof(filter_copy), "%s", filter);
    char* tokens[16]{};
    int token_count = 0;
    for (char* tok = std::strtok(filter_copy, ","); tok && token_count < 16;
         tok = std::strtok(nullptr, ",")) {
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
        for (int i = 0; i < token_count; ++i) {
            if (contains_ci(type, tokens[i]) || contains_ci(field, tokens[i])) {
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
        if (n > 0) write(STDERR_FILENO, buf, n);
        ++matches;
    }

    HP_INFO("vmstructs-probe: matches=%d", matches);
    return JNI_OK;
}
// Nothing to revert: this agent only reads VMStruct metadata and prints.
extern "C" JNIEXPORT void JNICALL Agent_OnUnload(JavaVM*) {}
