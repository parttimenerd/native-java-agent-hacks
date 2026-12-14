/*
 * agent_common.h — code shared by the three tty-capture agents
 * (tty_compressor, tty_ws, tty_jfr).
 *
 * Include from exactly one translation unit per agent; everything here is
 * inline or a template.
 *
 * What is shared:
 *   - Diagnostics:    log_error() / log_info()
 *   - Options:        Options + parse_options() — one parser, one vocabulary
 *   - Log file:       resolve_log_path(), LogBuffer (thread-safe gzip sink)
 *   - Stats:          write/byte/line counters
 *   - UL decorations: UlDecorations / emit_ul_line — "[uptime][level][tags] msg"
 *   - tty hook:       install_tty_hook() — per-instance vtable swap on `_tty`
 *   - UL hooks:       UlHooks — shared vtable patch on LogStdout/StderrOutput
 *
 * Hot-path rule (AGENTS.md rule 8): everything a hook calls — LogBuffer::append,
 * Stats — uses fixed buffers and atomics only; no allocation, no JNI.
 */
#pragma once

#include "hotpatch/hotpatch.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <climits>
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

#include <arpa/inet.h> // inet_pton (bind= validation)
#include <netinet/in.h>
#include <unistd.h> // getpid()
#include <zlib.h>

namespace tty_agents {

// ── Diagnostics ───────────────────────────────────────────────────────────────
//
// Every line is prefixed with "[<agent>]". Agents define short wrappers:
//
//   static constexpr std::string_view kAgent = "tty-ws";
//   #define ERR(...) tty_agents::log_error(kAgent, __VA_ARGS__)
//   #define INFO(verbose, ...) tty_agents::log_info(verbose, kAgent, __VA_ARGS__)

inline void log_error(std::string_view agent, const char* fmt, ...) {
    std::fprintf(stderr, "[%.*s] ERROR: ", static_cast<int>(agent.size()), agent.data());
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}

inline void log_info(bool verbose, std::string_view agent, const char* fmt, ...) {
    if (!verbose) return;
    std::fprintf(stderr, "[%.*s] ", static_cast<int>(agent.size()), agent.data());
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}

// One concise, always-on status line ("tty-capture[ws]: streaming on ..."),
// suppressed by the `quiet` option. Not a hot path (startup / shutdown only).
inline void log_notice(bool quiet, std::string_view tag, const char* fmt, ...) {
    if (quiet) return;
    std::fprintf(stderr, "tty-capture[%.*s]: ", static_cast<int>(tag.size()), tag.data());
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}

// ── Duplicate -agentpath ──────────────────────────────────────────────────────
//
// `-agentpath:lib.so -agentpath:lib.so` dlopens ONE copy of the library and
// calls Agent_OnLoad twice on the same globals. Agents set this flag when
// they load successfully and ignore (with a message) any later load.

inline bool already_loaded(bool loaded, std::string_view agent) {
    if (loaded) log_error(agent, "already loaded in this JVM — ignoring the duplicate -agentpath");
    return loaded;
}

// ── Options ───────────────────────────────────────────────────────────────────
//
// All three agents share one option vocabulary (comma-separated, via
// -agentpath:<lib>=<options>). Options that make no sense for an agent are
// rejected for it (e.g. port= for tty_compressor, logdir= for tty_jfr), so a
// typo or a misplaced option always fails startup loudly instead of being
// silently ignored.

constexpr int kDefaultPort = 7655;

struct Options {
    // Output location (tty_compressor, tty_ws). Either a directory that gets a
    // timestamped log_file_<YYYYMMDD_HHMMSS>_<pid>.gz, or an exact *.gz path.
    std::filesystem::path path{"."};
    bool path_is_file = false;
    int port = kDefaultPort;          // tty_ws only
    std::string bind = "127.0.0.1";   // tty_ws only: IPv4 address to listen on
    bool verbose = false;             // extra lifecycle messages + stats on stderr
    bool quiet = false;               // suppress the one startup / one exit status line
    bool skip_original_write = false; // capture only; do not forward to the console
    bool soft_install = false;        // a failed hook is not an error
    bool capture_ul = false;          // also hook -Xlog stdout/stderr outputs
};

// Which agent-specific options an agent accepts.
enum OptionFeatures : unsigned {
    kBaseOptions = 0,
    kLogFileOptions = 1u << 0, // logdir= / path= / file=
    kPortOption = 1u << 1,     // port= / bind=
};

inline constexpr const char* kOptionHelp =
    "options: logdir=<dir>, path=<file.gz|dir>, file=<alias of path>, port=<1-65535>, "
    "bind=<ipv4 address>, verbose, quiet, skip_original_write, soft_install, capture_ul";

// Parse `value` as a TCP port. Rejects anything but 1..65535 in plain digits.
inline std::optional<int> parse_port(std::string_view value) {
    if (value.empty() || value.size() > 5) return std::nullopt;
    int port = 0;
    for (const char c : value) {
        if (c < '0' || c > '9') return std::nullopt;
        port = port * 10 + (c - '0');
    }
    if (port < 1 || port > 65535) return std::nullopt;
    return port;
}

// Parse an -agentpath option string into `out`. Returns false (after logging
// an actionable error) on an unknown, misplaced or malformed option.
inline bool parse_options(const char* options, Options& out, unsigned features,
                          std::string_view agent) {
    if (!options) return true;
    std::string_view input{options};

    auto reject = [&](std::string_view opt, const char* why) {
        log_error(agent, "%s '%.*s' (%s)", why, static_cast<int>(opt.size()), opt.data(),
                  kOptionHelp);
        return false;
    };

    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto opt = input.substr(0, comma);
        const bool log_file_ok = (features & kLogFileOptions) != 0;

        if (opt.empty()) {
            // tolerate "a,,b" and a trailing comma
        } else if (opt.starts_with("logdir=")) {
            if (!log_file_ok) return reject(opt, "option not supported by this agent");
            const auto v = opt.substr(7);
            if (v.empty()) return reject(opt, "logdir= needs a directory");
            out.path = v;
            out.path_is_file = false;
        } else if (opt.starts_with("path=") || opt.starts_with("file=")) {
            if (!log_file_ok) return reject(opt, "option not supported by this agent");
            const auto v = opt.substr(5);
            if (v.empty()) return reject(opt, "path=/file= needs a value");
            out.path = v;
            // "*.gz" names the exact output file; anything else is a directory.
            out.path_is_file = out.path.extension() == ".gz";
        } else if (opt.starts_with("port=")) {
            if (!(features & kPortOption)) return reject(opt, "option not supported by this agent");
            const auto port = parse_port(opt.substr(5));
            if (!port) return reject(opt, "port must be a number in 1-65535");
            out.port = *port;
        } else if (opt.starts_with("bind=")) {
            if (!(features & kPortOption)) return reject(opt, "option not supported by this agent");
            const std::string v(opt.substr(5));
            in_addr probe{};
            if (v.empty() || ::inet_pton(AF_INET, v.c_str(), &probe) != 1)
                return reject(opt, "bind must be an IPv4 address such as 127.0.0.1 or 0.0.0.0");
            out.bind = v;
        } else if (opt == "logdir" || opt == "path" || opt == "file" || opt == "port" ||
                   opt == "bind") {
            // Typical when attaching with jcmd, whose parser splits "k=v" itself.
            return reject(opt, "missing '=<value>' (with jcmd JVMTI.agent_load, wrap the "
                               "options in an extra pair of quotes: '\"logdir=/tmp\"')");
        } else if (opt == "verbose") {
            out.verbose = true;
            out.quiet = false;
        } else if (opt == "quiet") {
            out.quiet = true; // no status lines at all (errors are still printed)
            out.verbose = false;
        } else if (opt == "skip_original_write") {
            out.skip_original_write = true;
        } else if (opt == "soft_install") {
            out.soft_install = true;
        } else if (opt == "capture_ul") {
            out.capture_ul = true;
        } else {
            return reject(opt, "unknown option");
        }

        if (comma == std::string_view::npos) break;
        input.remove_prefix(comma + 1);
    }
    return true;
}

// ── Log file path ─────────────────────────────────────────────────────────────

// Build <abs dir>/log_file_YYYYMMDD_HHMMSS_<pid>.gz. nullopt if the clock
// cannot be formatted (pathological).
inline std::optional<std::filesystem::path> make_log_path(const std::filesystem::path& dir) {
    std::error_code ec;
    auto base = std::filesystem::absolute(dir, ec).lexically_normal();
    if (ec) base = dir;

    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
    if (!::localtime_r(&now, &tm)) return std::nullopt;

    std::array<char, 32> ts{};
    if (std::strftime(ts.data(), ts.size(), "%Y%m%d_%H%M%S", &tm) == 0) return std::nullopt;

    return base / ("log_file_" + std::string(ts.data()) + "_" + std::to_string(::getpid()) + ".gz");
}

// The file an agent should write, from its parsed Options.
inline std::optional<std::filesystem::path> resolve_log_path(const Options& opts) {
    if (opts.path_is_file) return opts.path;
    return make_log_path(opts.path);
}

// ── Write statistics ──────────────────────────────────────────────────────────
//
// Two relaxed atomics on their own cache line; bumped by the hooks, read at
// shutdown for the verbose summary line.

struct alignas(64) Stats {
    std::atomic<uint64_t> writes{0};
    std::atomic<uint64_t> bytes{0};
    std::atomic<uint64_t> lines{0}; // '\n' count (UL messages count as one line each)

    void count(size_t len, uint64_t nl = 0) noexcept {
        writes.fetch_add(1, std::memory_order_relaxed);
        bytes.fetch_add(len, std::memory_order_relaxed);
        if (nl) lines.fetch_add(nl, std::memory_order_relaxed);
    }
    // A raw tty fragment: counts the newlines it contains.
    void count_text(const char* s, size_t len) noexcept {
        count(len, s ? static_cast<uint64_t>(std::count(s, s + len, '\n')) : 0);
    }
};

// ── LogBuffer ─────────────────────────────────────────────────────────────────
//
// Thread-safe, fixed-capacity gzip sink.
//
//   open()   — create the .gz file (at agent load, so a bad path fails early)
//   append() — hot path: memcpy into the buffer; gzwrite when it is full.
//              Never allocates or throws. The mutex is effectively uncontended
//              (tty writers already serialise on the JVM tty lock).
//   close()  — flush and close; deletes the file if nothing was ever written
//              or if any write failed, so no empty/corrupt captures are left.
//
// Capacity must fit in `unsigned` (gzwrite's length type).

template <size_t Capacity = 64 * 1024> class LogBuffer {
    static_assert(Capacity > 0 && Capacity <= static_cast<size_t>(UINT_MAX),
                  "Capacity must be in (0, UINT_MAX]");

    std::array<char, Capacity> buf_{};
    size_t size_ = 0;
    bool failed_ = false;    // permanent once set; later appends are dropped
    bool wrote_any_ = false; // true after the first successful gzwrite

    gzFile file_ = nullptr;
    std::filesystem::path path_;
    std::mutex mutex_;

    // Precondition: mutex_ held.
    bool flush_locked() noexcept {
        if (size_ == 0) return true;
        if (!file_ || failed_) return false;

        const int wrote = gzwrite(file_, buf_.data(), static_cast<unsigned>(size_));
        if (wrote != static_cast<int>(size_)) {
            int gz_errno = Z_OK;
            const char* msg = gzerror(file_, &gz_errno);
            std::fprintf(stderr, "[tty-capture] gzwrite failed: %d of %zu bytes%s%s\n", wrote,
                         size_, msg ? ": " : "", msg ? msg : "");
            failed_ = true;
            size_ = 0;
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
        file_ = gzopen(path_.c_str(), "wb9");
        if (!file_) {
            std::fprintf(stderr, "[tty-capture] could not open '%s' for gzip output: %s\n",
                         path_.string().c_str(), std::strerror(errno));
            return false;
        }
        return true;
    }

    void append(std::span<const char> data) noexcept {
        std::lock_guard lock(mutex_);
        if (!file_ || failed_) return;

        while (!data.empty()) {
            if (size_ == buf_.size() && !flush_locked()) return;

            const size_t n = std::min(data.size(), buf_.size() - size_);
            std::memcpy(buf_.data() + size_, data.data(), n);
            size_ += n;
            data = data.subspan(n);
        }
    }

    // Returns the path of the finished capture, or an empty path if the file
    // was removed (nothing captured, or a write error).
    std::filesystem::path close() noexcept {
        std::lock_guard lock(mutex_);
        if (!file_) return {};

        const bool flush_ok = flush_locked();
        const int close_result = gzclose(file_);
        file_ = nullptr;
        size_ = 0;

        if (close_result != Z_OK) {
            std::fprintf(stderr, "[tty-capture] gzclose failed for '%s'\n", path_.string().c_str());
        }
        if (!flush_ok || close_result != Z_OK || !wrote_any_) {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
            return {};
        }
        return path_;
    }

    bool is_open() const noexcept { return file_ != nullptr; }
    bool has_failed() const noexcept { return failed_; }
};

// ── LineAssembler ─────────────────────────────────────────────────────────────
//
// tty writes are fragments: one PrintCompilation line arrives as a dozen
// write() calls ("  195", " ", "1321", ...). Consumers that want one record
// per line (tty_ws frames, tty_jfr events) feed every write through this.
// emit(line, len) is called for each complete line (including its '\n');
// lines longer than Capacity are emitted in Capacity-sized pieces.
// Fixed buffer, no allocation; NOT thread-safe — callers serialise.

template <size_t Capacity> class LineAssembler {
    char buf_[Capacity];
    size_t len_ = 0;

  public:
    template <typename Emit> void feed(const char* str, size_t len, Emit&& emit) noexcept {
        while (len > 0) {
            const char* nl = static_cast<const char*>(std::memchr(str, '\n', len));
            size_t take = nl ? static_cast<size_t>(nl - str) + 1 : len;
            take = std::min(take, Capacity - len_);
            std::memcpy(buf_ + len_, str, take);
            len_ += take;
            str += take;
            len -= take;
            if (len_ == Capacity || buf_[len_ - 1] == '\n') {
                emit(static_cast<const char*>(buf_), len_);
                len_ = 0;
            }
        }
    }

    // Emit a trailing partial line (at shutdown).
    template <typename Emit> void flush(Emit&& emit) noexcept {
        if (len_ > 0) emit(static_cast<const char*>(buf_), len_);
        len_ = 0;
    }
};

// ── _tty hook (defaultStream::write) ──────────────────────────────────────────
//
// HotSpot's global `outputStream* tty` points at a heap-allocated
// defaultStream. Everything printed through it (PrintCompilation, thread dumps,
// deopt notices, ...) ends in defaultStream::write(const char*, size_t).
//
// We swap the vptr of that ONE object to a private vtable copy whose write
// slot points at the agent's hook (hp::InstanceVtablePatch); other
// outputStreams are untouched. The original write is saved in `orig` before
// the swap so the hook can forward to it from its very first call.
//
// HP_SLOT_ARGS uses `unsigned long` for size_t — correct on LP64 macOS/Linux.

using TtyWriteFn = void (*)(void* self, const char* str, size_t len);

enum class TtyHookResult {
    kInstalled,
    kNoTtySymbol,       // libjvm without a `tty` symbol
    kTtyNotInitialised, // _tty is still null (too early in JVM startup)
    kNoWriteSlot,       // defaultStream::write not found in the vtable
    kNoClassVtable,     // vtable for defaultStream not found
    kAlreadyRedirected, // another agent already swapped the vptr — refuse to stack
    kPatchFailed,       // InstanceVtablePatch::prepare failed
};

inline const char* describe(TtyHookResult r) {
    switch (r) {
    case TtyHookResult::kInstalled:
        return "installed";
    case TtyHookResult::kNoTtySymbol:
        return "_tty symbol not found in libjvm";
    case TtyHookResult::kTtyNotInitialised:
        return "_tty is not initialised yet";
    case TtyHookResult::kNoWriteSlot:
        return "defaultStream::write vtable slot not found (unsupported JVM?)";
    case TtyHookResult::kNoClassVtable:
        return "defaultStream vtable not found";
    case TtyHookResult::kAlreadyRedirected:
        return "defaultStream::write is already redirected by another agent; not stacking";
    case TtyHookResult::kPatchFailed:
        return "could not prepare the per-instance vtable copy";
    }
    return "?";
}

// True once the JVM has created the tty stream (it may be null before VMInit).
inline bool tty_initialised() {
    void* sym = hp::find_symbol("libjvm", hp::syms::tty);
    return sym && *static_cast<void**>(sym);
}

inline TtyHookResult install_tty_hook(hp::InstanceVtablePatch& patch, TtyWriteFn hook,
                                      std::atomic<TtyWriteFn>& orig, int* slot_out = nullptr) {
    void* sym = hp::find_symbol("libjvm", hp::syms::tty);
    if (!sym) return TtyHookResult::kNoTtySymbol;
    void* stream = *static_cast<void**>(sym);
    if (!stream) return TtyHookResult::kTtyNotInitialised;

    const auto spec = HP_SLOT_ARGS(defaultStream, write, char const*, unsigned long);
    const int slot = hp::find_vtable_slot(spec);
    if (slot < 0) return TtyHookResult::kNoWriteSlot;

    auto** class_vtable = static_cast<void**>(
        hp::find_symbol("libjvm", hp::make_vtable_sym("defaultStream").c_str()));
    if (!class_vtable) return TtyHookResult::kNoClassVtable;

    // Itanium ABI: the vtable symbol starts with offset-to-top and RTTI; the
    // function slots (what the vptr points at) begin two words in.
    void** live_vtable = *static_cast<void***>(stream);
    if (live_vtable[slot] != class_vtable[2 + slot]) return TtyHookResult::kAlreadyRedirected;

    if (!patch.prepare(stream, spec)) return TtyHookResult::kPatchFailed;
    orig.store(reinterpret_cast<TtyWriteFn>(live_vtable[slot]), std::memory_order_release);
    patch.patch_slot(slot, reinterpret_cast<void*>(hook));
    patch.commit(stream);
    if (slot_out) *slot_out = slot;
    return TtyHookResult::kInstalled;
}

// ── UL decorations ([uptime][level][tags]) ────────────────────────────────────
//
// The UL write hooks receive the bare message plus a LogDecorations object.
// HotSpot formats the decorations itself through
//   const char* LogDecorations::decoration(LogDecorators::Decorator, char*, size_t) const
// so no LogDecorations field offsets are needed. The Decorator enum values are
// found by name in LogDecorators::_name[][2] ({name, abbreviation}).

using DecorationFn = const char* (*)(const void* decorations, int decorator, char* buf, size_t len);

// LogDecorators::_name — table of decorator names, indexed by the enum value.
HP_MANGLE(log_decorator_names, "__ZN13LogDecorators5_nameE");

struct UlDecorations {
    DecorationFn fn = nullptr;
    int uptime = -1; // LogDecorators::uptime_decorator
    int level = -1;  // LogDecorators::level_decorator
    int tags = -1;   // LogDecorators::tags_decorator

    // Resolve once at install time. Leaves `fn` null (undecorated fallback) if
    // the function or the name table cannot be found.
    void resolve() {
        fn = reinterpret_cast<DecorationFn>(hp::find_fn_by_demangled(HP_FN_ARGS(
            LogDecorations, decoration, LogDecorators::Decorator, char*, unsigned long)));
        using NameRow = const char* const[2];
        const auto* names =
            static_cast<const NameRow*>(hp::find_symbol("libjvm", log_decorator_names));
        // ~12 rows; stop once all three are found (never read past the table).
        for (int i = 0; names && i < 32 && (uptime < 0 || level < 0 || tags < 0); ++i) {
            if (!names[i][0]) break;
            if (std::strcmp(names[i][0], "uptime") == 0) uptime = i;
            if (std::strcmp(names[i][0], "level") == 0) level = i;
            if (std::strcmp(names[i][0], "tags") == 0) tags = i;
        }
        if (level < 0 && tags < 0 && uptime < 0) fn = nullptr;
    }
    bool available() const { return fn != nullptr; }

    // Hot path: one decoration into dst (always NUL-terminated; empty if unavailable).
    void get(const void* decorations, int which, char* dst, size_t cap) const noexcept {
        dst[0] = '\0';
        if (fn && decorations && which >= 0) fn(decorations, which, dst, cap);
        dst[cap - 1] = '\0';
    }

    // Hot path: "[uptime][level][tags] " into dst (stack buffer, no allocation).
    // Returns the length written; 0 when decorations are unavailable.
    size_t prefix(const void* decorations, char* dst, size_t cap) const noexcept {
        if (!fn || !decorations || cap < 8) return 0;
        char part[64];
        size_t n = 0;
        for (const int which : {uptime, level, tags}) {
            get(decorations, which, part, sizeof(part));
            const size_t k = std::strlen(part);
            if (k == 0 || n + k + 3 >= cap) continue;
            dst[n++] = '[';
            std::memcpy(dst + n, part, k);
            n += k;
            dst[n++] = ']';
        }
        if (n > 0 && n + 1 < cap) dst[n++] = ' ';
        return n;
    }
};

// Emit one UL line exactly as a console user sees it ("[0.1s][info][gc] msg\n")
// through `sink(const char*, size_t)`. Short lines go out in ONE sink call from a
// stack buffer, so concurrent UL writers cannot interleave inside a line.
template <typename Sink>
inline void emit_ul_line(const UlDecorations& dec, const void* decorations, const char* msg,
                         size_t len, Sink&& sink) noexcept {
    char line[1024];
    const size_t p = dec.prefix(decorations, line, 256);
    if (p + len + 1 <= sizeof(line)) {
        std::memcpy(line + p, msg, len);
        line[p + len] = '\n';
        sink(static_cast<const char*>(line), p + len + 1);
        return;
    }
    if (p) sink(static_cast<const char*>(line), p);
    sink(msg, len);
    sink("\n", size_t{1});
}

// ── Unified Logging hooks (capture_ul) ────────────────────────────────────────
//
// `-Xlog:...` output to stdout/stderr does NOT go through tty: it is written
// by LogStdoutOutput / LogStderrOutput (both LogFileStreamOutput subclasses).
// capture_ul patches the shared write(const LogDecorations&, const char*) slot
// of both classes (hp::VtablePatch → affects every UL stdout/stderr output).
// File outputs (-Xlog:gc:file=...) are not hooked.

using UlWriteFn = void (*)(void* self, const void* decorations, const char* msg);

struct UlHooks {
    hp::VtablePatch<UlWriteFn> out; // LogStdoutOutput::write; .orig = original
    hp::VtablePatch<UlWriteFn> err; // LogStderrOutput::write; .orig = original

    // Returns the number of hooks installed (0..2).
    int install(UlWriteFn on_stdout, UlWriteFn on_stderr, bool verbose, std::string_view agent) {
        int n = 0;
        if (out._init(
                HP_SLOT_INHERITED_ARGS(LogStdoutOutput, LogFileStreamOutput, write, LogDecorations),
                on_stdout)) {
            log_info(verbose, agent, "LogStdoutOutput::write hooked");
            ++n;
        } else {
            log_error(agent, "capture_ul: could not hook LogStdoutOutput::write");
        }
        if (err._init(
                HP_SLOT_INHERITED_ARGS(LogStderrOutput, LogFileStreamOutput, write, LogDecorations),
                on_stderr)) {
            log_info(verbose, agent, "LogStderrOutput::write hooked");
            ++n;
        } else {
            log_error(agent, "capture_ul: could not hook LogStderrOutput::write");
        }
        return n;
    }

    void revert() {
        out.revert();
        err.revert();
    }
};

} // namespace tty_agents
