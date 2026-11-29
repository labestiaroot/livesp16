// Logging. Normal threads format and write directly (stderr and the log file, behind a mutex). Real-time threads
// must not: they call rtLog(), which copies a short fixed-size message into a lock-free queue; the UI loop calls
// Log::drainRealtime() to write those out. Messages are plain text lines "<time> <level> <tag>: <text>".
#pragma once

#include "base/Compiler.h"
#include "base/rt/MpscQueue.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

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
    static Log& instance(); // the process log (the one global of base/: logging must work before composition)

    void setLevel(LogLevel l) noexcept { level_ = l; }
    LogLevel level() const noexcept { return level_; }
    void setStderr(bool on) noexcept { stderr_ = on; }
    // Appends to `path` from now on (the previous file, if any, is closed). Each line is flushed; sync() makes the
    // file durable (the watchdog calls it every 2 s, plan §7.4).
    bool openFile(const std::string& path);
    void sync() noexcept;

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

    struct RtMessage
    {
        LogLevel level;
        char tag[15];
        char text[110];
    };

    LogLevel level_ = LogLevel::Info;
    bool stderr_ = true;
    std::FILE* file_ = nullptr;
    std::mutex mutex_;
    rt::MpscQueue<RtMessage, 256> rtQueue_;
    std::atomic<std::uint64_t> dropped_ {0};
};

#define APP_LOG_INFO(tag, ...) ::base::Log::instance().write(::base::LogLevel::Info, tag, __VA_ARGS__)
#define APP_LOG_WARN(tag, ...) ::base::Log::instance().write(::base::LogLevel::Warn, tag, __VA_ARGS__)
#define APP_LOG_ERROR(tag, ...) ::base::Log::instance().write(::base::LogLevel::Error, tag, __VA_ARGS__)
#define APP_LOG_DEBUG(tag, ...) ::base::Log::instance().write(::base::LogLevel::Debug, tag, __VA_ARGS__)
#define APP_RTLOG(tag, ...) ::base::Log::instance().realtime(::base::LogLevel::Info, tag, __VA_ARGS__)
} // namespace base
