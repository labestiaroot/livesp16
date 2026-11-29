#include "base/Log.h"

#include "base/os/File.h"
#include "base/os/Time.h"

#include <cstring>

namespace base
{
namespace
{
const char* levelName(LogLevel l) noexcept
{
    switch (l)
    {
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Error: return "ERROR";
    }
    return "?";
}
} // namespace

Log& Log::instance()
{
    static Log log;
    return log;
}

bool Log::openFile(const std::string& path)
{
    std::FILE* f = std::fopen(path.c_str(), "a");
    std::lock_guard lock(mutex_);
    if (file_ != nullptr)
        std::fclose(file_);
    file_ = f;
    return f != nullptr;
}

void Log::sync() noexcept
{
    std::lock_guard lock(mutex_);
    if (file_ != nullptr)
    {
        os::syncStdioFile(file_);
    }
}

void Log::write(LogLevel level, const char* tag, const char* format, ...) noexcept
{
    va_list args;
    va_start(args, format);
    vwrite(level, tag, format, args);
    va_end(args);
}

void Log::vwrite(LogLevel level, const char* tag, const char* format, va_list args) noexcept
{
    if (level < level_)
        return;
    char text[1024];
    std::vsnprintf(text, sizeof text, format, args);
    emit(level, tag, text);
}

void Log::emit(LogLevel level, const char* tag, const char* text) noexcept
{
    const std::int64_t ms = os::monotonicNs() / 1'000'000;
    std::lock_guard lock(mutex_);
    if (stderr_)
        std::fprintf(stderr, "%lld.%03lld %s %s: %s\n", static_cast<long long>(ms / 1000),
                     static_cast<long long>(ms % 1000), levelName(level), tag, text);
    if (file_ != nullptr)
    {
        std::fprintf(file_, "%lld.%03lld %s %s: %s\n", static_cast<long long>(ms / 1000),
                     static_cast<long long>(ms % 1000), levelName(level), tag, text);
        std::fflush(file_);
    }
}

void Log::realtime(LogLevel level, const char* tag, const char* format, ...) noexcept
{
    if (level < level_)
        return;
    RtMessage m {};
    m.level = level;
    std::strncpy(m.tag, tag, sizeof m.tag - 1);
    va_list args;
    va_start(args, format);
    std::vsnprintf(m.text, sizeof m.text, format, args);
    va_end(args);
    if (! rtQueue_.push(m))
        dropped_.fetch_add(1, std::memory_order_relaxed);
}

int Log::drainRealtime() noexcept
{
    int n = 0;
    RtMessage m;
    while (rtQueue_.pop(m))
    {
        emit(m.level, m.tag, m.text);
        ++n;
    }
    return n;
}
} // namespace base
