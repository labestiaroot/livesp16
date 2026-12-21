#include "base/Log.h"

#include "base/os/File.h"
#include "base/os/Time.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <system_error>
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

bool Log::writeSinkLocked(Sink& sink, const char* line, std::size_t lineLen, bool& failed, int& failErrno) noexcept
{
    failed = false;
    failErrno = 0;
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

        errno = 0;
        sink.file = std::fopen(sink.path.c_str(), "w");
        sink.writtenBytes = 0;
        if (sink.file == nullptr)
        {
            failErrno = errno != 0 ? errno : EIO;
            failed = true;
            closeSinkLocked(sink, /*syncBeforeClose=*/false);
            return false;
        }

        sink.fd.store(::fileno(sink.file), std::memory_order_release);
        constexpr char kRotated[] = "--- log rotated ---\n";
        constexpr std::size_t kRotatedLen = sizeof(kRotated) - 1;
        if (std::fwrite(kRotated, 1, kRotatedLen, sink.file) == kRotatedLen)
            sink.writtenBytes += kRotatedLen;
    }

    errno = 0;
    const std::size_t wrote = std::fwrite(line, 1, lineLen, sink.file);
    const int writeErrno = errno;
    errno = 0;
    const int flushRc = std::fflush(sink.file);
    const int flushErrno = errno;
    const int errFlag = std::ferror(sink.file);
    if (wrote != lineLen || flushRc != 0 || errFlag != 0)
    {
        failErrno = flushRc != 0 && flushErrno != 0 ? flushErrno : (writeErrno != 0 ? writeErrno : EIO);
        failed = true;
        closeSinkLocked(sink, /*syncBeforeClose=*/false);
        return false;
    }
    sink.writtenBytes += wrote;
    return true;
}

void Log::resetDedupLocked() noexcept
{
    hasLast_ = false;
    lastLevel_ = LogLevel::Info;
    lastTag_.clear();
    lastText_.clear();
    repeatCount_ = 0;
    lastRepeatFlushMs_ = 0;
}

void Log::flushPendingRepeatsLocked(std::int64_t ms) noexcept
{
    if (repeatCount_ == 0)
        return;
    char summary[64];
    std::snprintf(summary, sizeof summary, "last message repeated %llu time(s)",
                  static_cast<unsigned long long>(repeatCount_));
    repeatCount_ = 0;
    lastRepeatFlushMs_ = ms;
    emitRawLocked(lastLevel_, lastTag_.c_str(), summary, ms, /*allowFallback=*/true);
}

void Log::emitRawLocked(LogLevel level, const char* tag, const char* text, std::int64_t ms, bool allowFallback) noexcept
{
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

    if (stderr_.load(std::memory_order_relaxed)) // W6: main may retarget while a sink write is in flight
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

    bool primaryFailed = false;
    int primaryErrno = 0;
    bool mirrorFailed = false;
    int mirrorErrno = 0;
    const bool wrotePrimary = writeSinkLocked(primary_, line, lineLen, primaryFailed, primaryErrno);
    const bool wroteMirror = writeSinkLocked(mirror_, line, lineLen, mirrorFailed, mirrorErrno);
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

    const std::string_view fallbackPath = effectiveFallbackPathLocked();
    if (allowFallback && (primaryFailed || mirrorFailed) && primary_.file == nullptr && mirror_.file == nullptr &&
        ! fallbackActive_.load(std::memory_order_relaxed) && ! fallbackPath.empty())
    {
        const int failErrno = primaryFailed ? primaryErrno : mirrorErrno;
        const std::string fbStr(fallbackPath);
        const std::filesystem::path fbPath(fbStr);
        const std::filesystem::path parent = fbPath.parent_path();
        if (! parent.empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(parent, ec);
        }
        if (openSinkLocked(primary_, fbStr, kDefaultMaxFileBytes))
        {
            fallbackActive_.store(true, std::memory_order_release);
            char notice[512];
            std::snprintf(notice, sizeof notice, "log sink write failed (%s); switched to RAM fallback %s",
                          std::strerror(failErrno), fbStr.c_str());
            emitRawLocked(LogLevel::Warn, "log", notice, ms, /*allowFallback=*/false);
        }
    }
}

void Log::syncLocked() noexcept
{
    if (primary_.file != nullptr)
        os::syncStdioFile(primary_.file);
    if (mirror_.file != nullptr)
        os::syncStdioFile(mirror_.file);
    dirty_.store(false, std::memory_order_release);
}

std::string_view Log::effectiveFallbackPathLocked() const noexcept
{
    return hasCustomFallbackPath_ ? std::string_view(customFallbackPath_) : std::string_view(kDefaultFallbackPath);
}

bool Log::openFile(const std::string& path, std::size_t maxBytes)
{
    std::lock_guard lock(mutex_);
    if (repeatCount_ > 0)
        flushPendingRepeatsLocked(os::monotonicNs() / 1'000'000);
    resetDedupLocked();
    ringSeq_.store(0, std::memory_order_release);
    std::memset(ring_, 0, sizeof ring_);
    if (path != effectiveFallbackPathLocked())
        fallbackActive_.store(false, std::memory_order_release);
    return openSinkLocked(primary_, path, maxBytes);
}

bool Log::openMirrorFile(const std::string& path, std::size_t maxBytes)
{
    std::lock_guard lock(mutex_);
    return openSinkLocked(mirror_, path, maxBytes);
}

void Log::setFallbackPath(const std::string& path)
{
    std::lock_guard lock(mutex_);
    customFallbackPath_ = path;
    hasCustomFallbackPath_ = true;
}

void Log::closeFiles() noexcept
{
    std::lock_guard lock(mutex_);
    if (repeatCount_ > 0)
        flushPendingRepeatsLocked(os::monotonicNs() / 1'000'000);
    resetDedupLocked();
    const bool needSync = dirty_.load(std::memory_order_relaxed);
    closeSinkLocked(primary_, needSync);
    closeSinkLocked(mirror_, needSync);
    dirty_.store(false, std::memory_order_release);
    fallbackActive_.store(false, std::memory_order_release);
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
    if (repeatCount_ > 0)
        flushPendingRepeatsLocked(os::monotonicNs() / 1'000'000);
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
    if (level < level_.load(std::memory_order_relaxed)) // W6: any thread, main may retarget
        return;
    char text[1024];
    if (format != nullptr)
        std::vsnprintf(text, sizeof text, format, args); // NOLINT(clang-analyzer-valist.Uninitialized)
    else
        text[0] = '\0';
    emit(level, tag, text);
}

void Log::emit(LogLevel level, const char* tag, const char* text) noexcept
{
    const std::int64_t ms = os::monotonicNs() / 1'000'000;
    const char* safeTag = tag != nullptr ? tag : "";
    const char* safeText = text != nullptr ? text : "";

    std::lock_guard lock(mutex_);
    if (hasLast_ && level == lastLevel_ && lastTag_ == safeTag && lastText_ == safeText)
    {
        ++repeatCount_;
        if ((ms - lastRepeatFlushMs_) >= 10'000)
            flushPendingRepeatsLocked(ms);
        return;
    }
    if (repeatCount_ > 0)
        flushPendingRepeatsLocked(ms);
    hasLast_ = true;
    lastLevel_ = level;
    lastTag_ = safeTag;
    lastText_ = safeText;
    lastRepeatFlushMs_ = ms;
    emitRawLocked(level, safeTag, safeText, ms, /*allowFallback=*/true);
}

void Log::realtime(LogLevel level, const char* tag, const char* format, ...) noexcept
{
    if (level < level_.load(std::memory_order_relaxed)) // W6: RT read, main-thread setLevel
        return;
    RtMessage m {};
    m.level = level;
    if (tag != nullptr)
        std::strncpy(m.tag, tag, sizeof m.tag - 1);
    va_list args;
    va_start(args, format);
    if (format != nullptr)
        std::vsnprintf(m.text, sizeof m.text, format, args); // NOLINT(clang-analyzer-valist.Uninitialized)
    else
        m.text[0] = '\0';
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
