#include "base/Log.h"

#include "base/os/File.h"
#include "base/os/Time.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string_view>
#include <sys/stat.h> // lint-ok: POSIX stat for session log rotation
#include <unistd.h> // lint-ok: raw ::write for async-signal-safe crash ring dump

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

std::string prevPath(const std::string& path)
{
    constexpr std::string_view kExt = ".log";
    if (path.size() >= kExt.size() && path.compare(path.size() - kExt.size(), kExt.size(), kExt) == 0)
        return path.substr(0, path.size() - kExt.size()) + ".prev.log";
    return path + ".prev";
}

void writeAllFd(int fd, const char* data, std::size_t len) noexcept
{
    while (len > 0)
    {
        const ssize_t w = ::write(fd, data, len);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return;
        }
        data += w;
        len -= static_cast<std::size_t>(w);
    }
}
} // namespace

Log& Log::instance()
{
    static Log log;
    return log;
}

void Log::closeSinkLocked(Sink& sink, bool syncBeforeClose) noexcept
{
    if (sink.file != nullptr)
    {
        std::fflush(sink.file);
        if (syncBeforeClose)
            os::syncStdioFile(sink.file);
        sink.fd.store(-1, std::memory_order_release);
        std::fclose(sink.file);
        sink.file = nullptr;
    }
    else
    {
        sink.fd.store(-1, std::memory_order_release);
    }
    sink.path.clear();
    sink.writtenBytes = 0;
    sink.maxBytes = kDefaultMaxFileBytes;
}

bool Log::openSinkLocked(Sink& sink, const std::string& path, std::size_t maxBytes) noexcept
{
    closeSinkLocked(sink, dirty_.load(std::memory_order_relaxed));
    if (path.empty())
        return false;

    struct stat st {};
    if (::stat(path.c_str(), &st) == 0 && st.st_size > 0)
    {
        const std::string prev = prevPath(path);
        std::remove(prev.c_str());
        std::rename(path.c_str(), prev.c_str());
    }

    std::FILE* f = std::fopen(path.c_str(), "w");
    if (f == nullptr)
        return false;

    sink.file = f;
    sink.path = path;
    sink.writtenBytes = 0;
    sink.maxBytes = maxBytes;
    sink.fd.store(::fileno(f), std::memory_order_release);
    return true;
}

bool Log::writeSinkLocked(Sink& sink, const char* line, std::size_t lineLen) noexcept
{
    if (sink.file == nullptr)
        return false;

    if (sink.maxBytes > 0 && sink.writtenBytes > 0 && (sink.writtenBytes + lineLen > sink.maxBytes || sink.writtenBytes >= sink.maxBytes))
    {
        std::fflush(sink.file);
        sink.fd.store(-1, std::memory_order_release);
        std::fclose(sink.file);
        sink.file = nullptr;

        const std::string prev = prevPath(sink.path);
        std::remove(prev.c_str());
        std::rename(sink.path.c_str(), prev.c_str());

        sink.file = std::fopen(sink.path.c_str(), "w");
        sink.writtenBytes = 0;
        if (sink.file == nullptr)
            return false;

        sink.fd.store(::fileno(sink.file), std::memory_order_release);
        constexpr char kRotated[] = "--- log rotated ---\n";
        constexpr std::size_t kRotatedLen = sizeof(kRotated) - 1;
        if (std::fwrite(kRotated, 1, kRotatedLen, sink.file) == kRotatedLen)
            sink.writtenBytes += kRotatedLen;
    }

    if (std::fwrite(line, 1, lineLen, sink.file) == lineLen)
        sink.writtenBytes += lineLen;
    std::fflush(sink.file);
    return true;
}

void Log::syncLocked() noexcept
{
    if (primary_.file != nullptr)
        os::syncStdioFile(primary_.file);
    if (mirror_.file != nullptr)
        os::syncStdioFile(mirror_.file);
    dirty_.store(false, std::memory_order_release);
}

bool Log::openFile(const std::string& path, std::size_t maxBytes)
{
    std::lock_guard lock(mutex_);
    return openSinkLocked(primary_, path, maxBytes);
}

bool Log::openMirrorFile(const std::string& path, std::size_t maxBytes)
{
    std::lock_guard lock(mutex_);
    return openSinkLocked(mirror_, path, maxBytes);
}

void Log::closeFiles() noexcept
{
    std::lock_guard lock(mutex_);
    const bool needSync = dirty_.load(std::memory_order_relaxed);
    closeSinkLocked(primary_, needSync);
    closeSinkLocked(mirror_, needSync);
    dirty_.store(false, std::memory_order_release);
}

void Log::closeMirrorFile() noexcept
{
    std::lock_guard lock(mutex_);
    const bool needSync = dirty_.load(std::memory_order_relaxed);
    closeSinkLocked(mirror_, needSync);
    if (primary_.file == nullptr)
        dirty_.store(false, std::memory_order_release);
}

void Log::sync() noexcept
{
    std::lock_guard lock(mutex_);
    syncLocked();
}

void Log::syncIfDirty() noexcept
{
    if (! dirty_.load(std::memory_order_acquire))
        return;
    std::lock_guard lock(mutex_);
    if (! dirty_.load(std::memory_order_acquire))
        return;
    syncLocked();
}

void Log::dumpRecentToFd(int fd) const noexcept
{
    if (fd < 0)
        return;
    const std::uint64_t seq = ringSeq_.load(std::memory_order_acquire);
    const std::uint64_t start = seq > kRingCapacity ? seq - kRingCapacity : 0;
    for (std::uint64_t i = start; i < seq; ++i)
    {
        const char* slot = ring_[i % kRingCapacity];
        std::size_t len = 0;
        while (len < kRingLineBytes - 1 && slot[len] != '\0')
            ++len;
        if (len > 0)
            writeAllFd(fd, slot, len);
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
    std::vsnprintf(text, sizeof text, format != nullptr ? format : "", args);
    emit(level, tag, text);
}

void Log::emit(LogLevel level, const char* tag, const char* text) noexcept
{
    const std::int64_t ms = os::monotonicNs() / 1'000'000;
    const char* safeTag = tag != nullptr ? tag : "";
    const char* safeText = text != nullptr ? text : "";

    char line[1200];
    const int formatted = std::snprintf(line, sizeof line, "%lld.%03lld %s %s: %s\n",
                                        static_cast<long long>(ms / 1000), static_cast<long long>(ms % 1000),
                                        levelName(level), safeTag, safeText);
    if (formatted <= 0)
        return;
    std::size_t lineLen = static_cast<std::size_t>(formatted);
    if (lineLen >= sizeof line)
    {
        lineLen = sizeof line - 1;
        line[lineLen - 1] = '\n';
        line[lineLen] = '\0';
    }

    std::lock_guard lock(mutex_);
    if (stderr_)
        std::fwrite(line, 1, lineLen, stderr);

    const std::uint64_t seq = ringSeq_.load(std::memory_order_relaxed);
    char* slot = ring_[seq % kRingCapacity];
    if (lineLen < kRingLineBytes)
    {
        std::memcpy(slot, line, lineLen + 1);
    }
    else
    {
        std::memcpy(slot, line, kRingLineBytes - 2);
        slot[kRingLineBytes - 2] = '\n';
        slot[kRingLineBytes - 1] = '\0';
    }
    ringSeq_.store(seq + 1, std::memory_order_release);

    const bool wrotePrimary = writeSinkLocked(primary_, line, lineLen);
    const bool wroteMirror = writeSinkLocked(mirror_, line, lineLen);
    if (wrotePrimary || wroteMirror)
    {
        dirty_.store(true, std::memory_order_release);
        if (level >= LogLevel::Warn && (! hasWarnErrSync_ || (ms - lastWarnErrSyncMs_) >= 250))
        {
            syncLocked();
            lastWarnErrSyncMs_ = ms;
            hasWarnErrSync_ = true;
        }
    }
}

void Log::realtime(LogLevel level, const char* tag, const char* format, ...) noexcept
{
    if (level < level_)
        return;
    RtMessage m {};
    m.level = level;
    if (tag != nullptr)
        std::strncpy(m.tag, tag, sizeof m.tag - 1);
    va_list args;
    va_start(args, format);
    std::vsnprintf(m.text, sizeof m.text, format != nullptr ? format : "", args);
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
