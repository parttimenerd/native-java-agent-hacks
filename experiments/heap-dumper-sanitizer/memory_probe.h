// memory_probe.h — fault-free reads of memory the agent does not own.
//
// The sanitizer discovers DumpWriter / HeapDumpDCmd field layouts at run time
// (neither type is in gHotSpotVMStructs), which means dereferencing words that
// merely *look* like pointers.  Everything here checks that the memory is
// mapped before touching it, so a mis-guessed field can never SEGV the JVM.
#pragma once

#include <cstddef>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <malloc/malloc.h>
#else
#include <malloc.h>
#include <sys/uio.h>
#endif

namespace probe {

// Cheap shape filter for "could this word be a heap pointer?".
inline bool ptr_plausible(const void* v) {
    uintptr_t u = (uintptr_t)v;
    return u >= 0x10000 && (u >> 48) == 0 && (u % 16) == 0;
}

// Copy n bytes from addr into out only if every touched page is mapped.
inline bool safe_read(const void* addr, void* out, size_t n) {
#if defined(__APPLE__)
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), (vm_address_t)addr, (vm_size_t)n, (vm_address_t)out,
                             &got) == KERN_SUCCESS &&
           got == n;
#else
    // process_vm_readv on our own pid: EFAULT for unmapped / PROT_NONE ranges,
    // but it faults in mapped-yet-untouched anonymous pages.  A /proc/self/
    // pagemap "present" check wrongly rejects those (e.g. the never-written
    // tail of a fresh malloc'd buffer, or the whole buffer before its first
    // write), so it is only the fallback when the syscall is unavailable.
    struct iovec local = {out, n};
    struct iovec remote = {const_cast<void*>(addr), n};
    ssize_t r = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    if (r == (ssize_t)n) return true;
    if (r >= 0 || (errno != ENOSYS && errno != EPERM)) return false;
    static int pm_fd = -2; // racy first init is benign: both racers open the same file
    if (pm_fd == -2) pm_fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (pm_fd < 0) return false;
    uintptr_t a = (uintptr_t)addr, last = (uintptr_t)addr + n - 1;
    for (uintptr_t pg = a & ~(uintptr_t)0xfff; pg <= last; pg += 4096) {
        uint64_t e = 0;
        if (pread(pm_fd, &e, 8, (off_t)((pg >> 12) * 8)) != 8) return false;
        if (!(e & (1ULL << 63))) return false; // page not present
    }
    memcpy(out, addr, n);
    return true;
#endif
}

template <typename T> inline bool read_field(const void* obj, size_t off, T* out) {
    return safe_read((const char*)obj + off, out, sizeof(T));
}

// Copy the C string at s (at most cap-1 bytes) into out, page by page.
// Returns its length, or SIZE_MAX when it is not a NUL-terminated string
// within cap bytes of readable memory.
inline size_t read_cstr(const char* s, char* out, size_t cap) {
    size_t total = 0;
    while (total < cap - 1) {
        size_t step = 4096 - ((uintptr_t)s % 4096);
        if (step > cap - 1 - total) step = cap - 1 - total;
        if (!safe_read(s, out + total, step)) return SIZE_MAX;
        for (size_t i = 0; i < step; i++) {
            if (out[total + i] == 0) return total + i;
        }
        s += step;
        total += step;
    }
    return SIZE_MAX;
}

// Read a printable-ASCII path (absolute if require_abs) from the char* `s`.
inline bool read_path(const char* s, char* out, size_t cap, bool require_abs) {
    if (!ptr_plausible(s)) return false;
    size_t len = read_cstr(s, out, cap);
    if (len == SIZE_MAX || len < 2 || (require_abs && out[0] != '/')) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)out[i];
        if (ch < 0x20 || ch > 0x7e) return false;
    }
    return true;
}

// Usable allocation size of a malloc'd pointer (0 if it does not look like
// one).  Only call on pointers that passed ptr_plausible() and safe_read().
inline size_t malloc_usable(const void* p) {
#ifdef __APPLE__
    return malloc_size(p); // returns 0 for non-malloc pointers
#else
    // glibc's malloc_usable_size() trusts the chunk header at p-8 and crashes
    // on non-heap pointers, so sanity-check that header first:
    //   bits [63:3] chunk size (16-byte multiple), bits [2:0] status flags.
    static constexpr size_t kMaxPlausible = 256u * 1024u * 1024u;
    size_t hdr;
    if (!safe_read(static_cast<const char*>(p) - sizeof(size_t), &hdr, sizeof(hdr))) return 0;
    size_t chunk_sz = hdr & ~(size_t)0x7;
    if (chunk_sz < 32 || chunk_sz > kMaxPlausible || (chunk_sz & 0xF) != 0) return 0;
    return malloc_usable_size(const_cast<void*>(p));
#endif
}

} // namespace probe
