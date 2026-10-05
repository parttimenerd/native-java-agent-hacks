/*
 * agent_common.h — shared utilities for the tty-hijack agent family.
 *
 * Include this header from exactly one translation unit per agent.
 * All definitions are inline / templates; no ODR issues from multiple TUs.
 *
 * What is shared:
 *   - Diagnostics: log_error() / log_info()
 *   - Platform:    safe_localtime(), current_pid()
 *   - Path:        has_gz_extension(), make_log_path()
 *   - Stats:       write/byte counters
 *   - LogBuffer:   thread-safe fixed-capacity gzip sink
 *
 * Agents that produce a gz file use LogBuffer<> and make_log_path().
 * Agents that only stream (no gz) still use Diagnostics, Stats, and
 * the platform helpers.
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <zlib.h>

#ifdef _WIN32
#  include <process.h>   // _getpid()
#else
#  include <unistd.h>    // getpid()
#endif

namespace tty_agents {

// ── Diagnostics ───────────────────────────────────────────────────────────────
//
// Pass the agent name (e.g. "tty-compressor") as the first argument.
// Agents that want shorter call sites define local wrappers after including
// this header:
//
//   static constexpr std::string_view kAgent = "tty-ws";
//   #define ERR(...) tty_agents::log_error(kAgent, __VA_ARGS__)
//   #define INFO(verbose, ...) tty_agents::log_info(verbose, kAgent, __VA_ARGS__)

inline void log_error(std::string_view agent, const char* fmt, ...) {
    std::fprintf(stderr, "[%.*s] ERROR: ",
                 static_cast<int>(agent.size()), agent.data());
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}

inline void log_info(bool verbose, std::string_view agent, const char* fmt, ...) {
    if (!verbose) return;
    std::fprintf(stderr, "[%.*s] ",
                 static_cast<int>(agent.size()), agent.data());
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}

// ── Platform helpers ──────────────────────────────────────────────────────────

// Thread-safe localtime. Prefer localtime_r / localtime_s over std::localtime,
// which may return a pointer to shared storage.
inline bool safe_localtime(std::time_t t, std::tm& result) {
#ifdef _WIN32
    return ::localtime_s(&result, &t) == 0;
#else
    return ::localtime_r(&t, &result) != nullptr;
#endif
}

inline int current_pid() {
#ifdef _WIN32
    return static_cast<int>(::_getpid());
#else
    return static_cast<int>(::getpid());
#endif
}

// ── Path helpers ──────────────────────────────────────────────────────────────

// Requires lowercase .gz — case-insensitivity is not needed for a diagnostic
// tool, and avoiding the tolower loop keeps the code simple.
inline bool has_gz_extension(const std::filesystem::path& p) {
    return p.extension() == ".gz";
}

// Build an absolute timestamped log path inside `dir`:
//   <abs_dir>/log_file_YYYYMMDD_HHMMSS_<pid>.gz
//
// Returns nullopt if strftime fails (pathological system clock condition).
inline std::optional<std::filesystem::path>
make_log_path(const std::filesystem::path& dir) {
    std::error_code ec;
    auto base = std::filesystem::absolute(dir, ec);
    if (ec) base = dir;

    const auto now =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    std::tm tm{};
    if (!safe_localtime(now, tm)) return std::nullopt;

    std::array<char, 32> ts{};
    if (std::strftime(ts.data(), ts.size(), "%Y%m%d_%H%M%S", &tm) == 0)
        return std::nullopt;

    return base / ("log_file_" + std::string(ts.data()) + "_" +
                   std::to_string(current_pid()) + ".gz");
}

// ── Write statistics ──────────────────────────────────────────────────────────
//
// Two relaxed atomics on their own cache line.
// Increment from hooked_write; read at shutdown.

struct alignas(64) Stats {
    std::atomic<uint64_t> writes{0};
    std::atomic<uint64_t> bytes{0};
};

// ── LogBuffer ─────────────────────────────────────────────────────────────────
//
// Thread-safe, fixed-capacity gzip write buffer.
//
// Design constraints (AGENTS.md rule 8):
//   - append() is called on the JVM tty hot path, which may hold the JVM tty
//     lock. It must never allocate, throw, or block indefinitely.
//   - The internal std::mutex is uncontended in the common case (only the JIT
//     compiler thread writes; the shutdown path reads).
//
// Lifecycle: open() → append()* → close()
//   - open()  : opens the gzip file.
//   - append(): buffers data; flushes to gzip when the buffer is full.
//   - close() : flushes remaining data, closes the file, and removes the file
//               if nothing was written or if any step failed.
//
// Template parameter Capacity must be ≤ UINT_MAX (gzwrite takes unsigned).
// 64 KiB is the production default; smaller values are used in tests.

template <size_t Capacity = 64 * 1024>
class LogBuffer {
    static_assert(Capacity > 0 && Capacity <= static_cast<size_t>(UINT_MAX),
                  "Capacity must be in (0, UINT_MAX]");

    std::array<char, Capacity> buf_{};
    size_t size_      = 0;
    bool   failed_    = false;  // permanent once set; drops silently after
    bool   wrote_any_ = false;  // true after the first successful gzwrite

    gzFile file_ = nullptr;
    std::filesystem::path path_;
    std::mutex mutex_;

    // Precondition: mutex_ held.
    bool flush_locked() noexcept {
        if (size_ == 0) return true;
        if (!file_ || failed_) return false;

        const int w = gzwrite(file_, buf_.data(), static_cast<unsigned>(size_));
        if (w != static_cast<int>(size_)) {
            int gz_errno = Z_OK;
            const char* msg = gzerror(file_, &gz_errno);
            std::fprintf(stderr, "[tty-agent] gzwrite failed: %d of %zu bytes%s%s\n",
                         w, size_, msg ? ": " : "", msg ? msg : "");
            failed_ = true;
            size_   = 0;
            return false;
        }
        wrote_any_ = true;
        size_ = 0;
        return true;
    }

public:
    bool open(const std::filesystem::path& path) {
        std::lock_guard lock(mutex_);
        path_ = path;

#ifdef _WIN32
        file_ = gzopen_w(path_.c_str(), L"wb9");
#else
        file_ = gzopen(path_.c_str(), "wb9");
#endif
        if (!file_) {
            std::fprintf(stderr, "[tty-agent] could not open '%s' for gzip output\n",
                         path_.string().c_str());
            return false;
        }
        return true;
    }

    // noexcept: called from hooked_write on the JVM hot path.
    void append(std::span<const char> data) noexcept {
        std::lock_guard lock(mutex_);
        if (!file_ || failed_) return;

        while (!data.empty()) {
            if (size_ == buf_.size())
                if (!flush_locked()) return;

            const size_t n = std::min(data.size(), buf_.size() - size_);
            std::memcpy(buf_.data() + size_, data.data(), n);
            size_ += n;
            data   = data.subspan(n);
        }
    }

    // Flush, close, remove-on-error-or-empty.
    // noexcept: called from VMDeath / Agent_OnUnload.
    void close() noexcept {
        std::lock_guard lock(mutex_);
        if (!file_) return;

        const bool flush_ok    = flush_locked();
        const int  close_result = gzclose(file_);
        file_ = nullptr;
        size_ = 0;

        if (close_result != Z_OK)
            std::fprintf(stderr, "[tty-agent] gzclose failed for '%s'\n",
                         path_.string().c_str());

        // Remove the file if it is empty (wrote_any_ == false) or corrupt.
        if (!flush_ok || close_result != Z_OK || !wrote_any_) {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
        }
    }

    // True while the gzip file is open and healthy.
    bool is_open()    const noexcept { return file_ != nullptr; }
    bool has_failed() const noexcept { return failed_; }
};

} // namespace tty_agents
