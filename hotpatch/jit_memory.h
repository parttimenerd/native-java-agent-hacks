#pragma once

#include "hotpatch.h"

#include <cstddef>
#include <cstring>
#include <sys/mman.h>

#if defined(__APPLE__) && defined(__aarch64__)
#include <pthread.h>
#endif

namespace hp {

inline void* alloc_jit_page(size_t size) {
#if defined(__APPLE__) && defined(__aarch64__)
    void* page = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
#else
    void* page = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
    if (page == MAP_FAILED) {
        HP_ERR("jit_memory: mmap executable page failed");
        return nullptr;
    }
    return page;
}

inline void jit_write_begin(void* page, size_t size) {
#if defined(__APPLE__) && defined(__aarch64__)
    pthread_jit_write_protect_np(false);
#endif
    std::memset(page, 0, size);
}

inline void jit_write_end(void* page, size_t size) {
#if defined(__APPLE__) && defined(__aarch64__)
    pthread_jit_write_protect_np(true);
#endif
    __builtin___clear_cache(reinterpret_cast<char*>(page),
                            reinterpret_cast<char*>(page) + size);
}

inline void free_jit_page(void* page, size_t size) {
    if (!page) return;
    munmap(page, size);
}

} // namespace hp