// Logging. Normal threads format and write directly (stderr and the log file, behind a mutex). Real-time threads
// must not: they call rtLog(), which copies a short fixed-size message into a lock-free queue; the UI loop calls
// Log::drainRealtime() to write those out. Messages are plain text lines "<time> <level> <tag>: <text>".
#pragma once

#include "base/Compiler.h"
#include "base/rt/MpscQueue.h"

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>

namespace base
{
enum class LogLevel : std::uint8_t
{
    Debug,
    Info,
    Warn,
    Error,
};

class Log
{
public:
    static constexpr std::size_t kDefaultMaxFileBytes = 2u * 1024u * 1024u;
    static constexpr std::size_t kRingCapacity = 64;
    static constexpr std::size_t kRingLineBytes = 256;
    static constexpr const char* kDefaultFallbackPath = "/tmp/livesp16/livesp16.log";

    static Log& instance(); // the process log (the one global of base/: logging must work before composition)

    // W6: relaxed atomics — RT threads read the level and the stderr flag, the main thread sets them; a plain
    // member here is a data race (TSAN) and a torn read on the flag.
    void setLevel(LogLevel l) noexcept { level_.store(l, std::memory_order_relaxed); }
    LogLevel level() const noexcept { return level_.load(std::memory_order_relaxed); }
    void setStderr(bool on) noexcept { stderr_.store(on, std::memory_order_relaxed); }

    // Rotates any existing non-empty file at `path` to `.prev` and opens a fresh log sink capped at `maxBytes`.
    bool openFile(const std::string& path, std::size_t maxBytes = kDefaultMaxFileBytes);
    bool openMirrorFile(const std::string& path, std::size_t maxBytes = kDefaultMaxFileBytes);
    void setFallbackPath(const std::string& path);
    bool fallbackActive() const noexcept { return fallbackActive_.load(std::memory_order_acquire); }
    void closeFiles() noexcept;
    void closeMirrorFile() noexcept;

    void sync() noexcept;
    void syncIfDirty() noexcept;

    const std::atomic<int>* primaryFdAtomic() const noexcept { return &primary_.fd; }
    const std::atomic<int>* mirrorFdAtomic() const noexcept { return &mirror_.fd; }
    int primaryFd() const noexcept { return primary_.fd.load(std::memory_order_acquire); }
    int mirrorFd() const noexcept { return mirror_.fd.load(std::memory_order_acquire); }

    // Async-signal-safe: writes the recent ring-buffer lines directly to `fd` using raw ::write().
    void dumpRecentToFd(int fd) const noexcept;

    void write(LogLevel level, const char* tag, const char* format, ...) noexcept APP_PRINTF_FORMAT(4, 5);
    void vwrite(LogLevel level, const char* tag, const char* format, va_list args) noexcept APP_PRINTF_FORMAT(4, 0);

    // Real-time safe: formats into a fixed buffer on the caller's stack (vsnprintf does not allocate for %d/%s/%f
    // conversions with glibc) and enqueues it. Dropped (and counted) when the queue is full.
    void realtime(LogLevel level, const char* tag, const char* format, ...) noexcept APP_PRINTF_FORMAT(4, 5);
    // Writes the queued real-time messages. Returns how many were written.
    int drainRealtime() noexcept;
    std::uint64_t droppedRealtime() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    Log() = default;
    void emit(LogLevel level, const char* tag, const char* text) noexcept;

    struct Sink
    {
        std::FILE* file = nullptr;
        std::string path;
        std::size_t writtenBytes = 0;
        std::size_t maxBytes = kDefaultMaxFileBytes;
        std::atomic<int> fd {-1};
    };

    bool openSinkLocked(Sink& sink, const std::string& path, std::size_t maxBytes) noexcept;
    void closeSinkLocked(Sink& sink, bool syncBeforeClose) noexcept;
    bool writeSinkLocked(Sink& sink, const char* line, std::size_t lineLen, bool& failed, int& failErrno) noexcept;
    void emitRawLocked(LogLevel level, const char* tag, const char* text, std::int64_t ms, bool allowFallback) noexcept;
    void flushPendingRepeatsLocked(std::int64_t ms) noexcept;
    void resetDedupLocked() noexcept;
    void syncLocked() noexcept;
    std::string_view effectiveFallbackPathLocked() const noexcept;

    struct RtMessage
    {
        LogLevel level;
        char tag[15];
        char text[110];
    };

    std::atomic<LogLevel> level_ {LogLevel::Info};
    std::atomic<bool> stderr_ {true};
    Sink primary_;
    Sink mirror_;
    std::string customFallbackPath_;
    bool hasCustomFallbackPath_{false};
    std::atomic<bool> fallbackActive_ {false};
    std::atomic<bool> dirty_ {false};
    std::int64_t lastWarnErrSyncMs_ {0};
    bool hasWarnErrSync_ {false};
    bool hasLast_ {false};
    LogLevel lastLevel_ {LogLevel::Info};
    std::string lastTag_;
    std::string lastText_;
    std::uint64_t repeatCount_ {0};
    std::int64_t lastRepeatFlushMs_ {0};
    char ring_[kRingCapacity][kRingLineBytes] {};
    std::atomic<std::uint64_t> ringSeq_ {0};
    std::mutex mutex_;
    rt::MpscQueue<RtMessage, 256> rtQueue_;
    std::atomic<std::uint64_t> dropped_ {0};
};

#define APP_LOG_INFO(tag, ...) ::base::Log::instance().write(::base::LogLevel::Info, tag, __VA_ARGS__)
#define APP_LOG_WARN(tag, ...) ::base::Log::instance().write(::base::LogLevel::Warn, tag, __VA_ARGS__)
#define APP_LOG_ERROR(tag, ...) ::base::Log::instance().write(::base::LogLevel::Error, tag, __VA_ARGS__)
#define APP_LOG_DEBUG(tag, ...) ::base::Log::instance().write(::base::LogLevel::Debug, tag, __VA_ARGS__)
#define APP_RTLOG(tag, ...) ::base::Log::instance().realtime(::base::LogLevel::Info, tag, __VA_ARGS__)
#define APP_RTLOG_WARN(tag, ...) ::base::Log::instance().realtime(::base::LogLevel::Warn, tag, __VA_ARGS__)
#define APP_RTLOG_ERROR(tag, ...) ::base::Log::instance().realtime(::base::LogLevel::Error, tag, __VA_ARGS__)
} // namespace base
