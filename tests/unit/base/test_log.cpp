#include "base/Log.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
std::atomic<unsigned> gDirSeq {0};

struct TempDir
{
    fs::path path;

    TempDir()
    {
        const auto seq = gDirSeq.fetch_add(1, std::memory_order_relaxed);
        path = fs::path("/tmp") / ("livesp16-test-log-" + std::to_string(::getpid()) + "-" + std::to_string(seq));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }

    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator= (const TempDir&) = delete;
};

struct LogStateGuard
{
    LogStateGuard()
    {
        auto& log = base::Log::instance();
        log.closeFiles();
        log.drainRealtime();
        log.setFallbackPath(base::Log::kDefaultFallbackPath);
        log.setStderr(false);
        log.setLevel(base::LogLevel::Info);
    }

    ~LogStateGuard()
    {
        auto& log = base::Log::instance();
        log.drainRealtime();
        log.closeFiles();
        log.setFallbackPath(base::Log::kDefaultFallbackPath);
        log.setLevel(base::LogLevel::Info);
        log.setStderr(true);
    }

    LogStateGuard(const LogStateGuard&) = delete;
    LogStateGuard& operator= (const LogStateGuard&) = delete;
};

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::size_t countOccurrences(const std::string& text, const std::string& needle)
{
    if (needle.empty())
        return 0;
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos)
    {
        ++count;
        pos += needle.size();
    }
    return count;
}
} // namespace

TEST_CASE("Log: basic file write and level filtering")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path logPath = dir.path / "basic.log";
    REQUIRE(log.openFile(logPath.string()));
    REQUIRE(log.primaryFd() >= 0);
    REQUIRE(log.mirrorFd() == -1);

    log.setLevel(base::LogLevel::Info);
    REQUIRE(log.level() == base::LogLevel::Info);

    APP_LOG_DEBUG("unit", "debug-filtered-msg");
    APP_LOG_INFO("unit", "info-written-msg %d", 42);
    APP_LOG_WARN("unit", "warn-written-msg");
    APP_LOG_ERROR("unit", "error-written-msg");

    log.closeFiles();
    REQUIRE(log.primaryFd() == -1);

    const std::string content = readFileText(logPath);
    REQUIRE(content.find("debug-filtered-msg") == std::string::npos);
    REQUIRE(content.find("INFO unit: info-written-msg 42") != std::string::npos);
    REQUIRE(content.find("WARN unit: warn-written-msg") != std::string::npos);
    REQUIRE(content.find("ERROR unit: error-written-msg") != std::string::npos);

    // Enabling Debug level writes DEBUG lines.
    REQUIRE(log.openFile(logPath.string()));
    log.setLevel(base::LogLevel::Debug);
    APP_LOG_DEBUG("unit", "debug-visible-msg");
    log.closeFiles();

    const std::string debugContent = readFileText(logPath);
    REQUIRE(debugContent.find("DEBUG unit: debug-visible-msg") != std::string::npos);
}

TEST_CASE("Log: session rotation preserves prev log and skips empty reopen")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path logPath = dir.path / "session.log";
    const fs::path prevPath = dir.path / "session.prev.log";

    // Session 1: write non-empty content.
    REQUIRE(log.openFile(logPath.string()));
    APP_LOG_INFO("sess", "session-one-payload");
    log.closeFiles();

    REQUIRE(fs::exists(logPath));
    REQUIRE_FALSE(fs::exists(prevPath));

    // Session 2: reopening non-empty .log rotates it to .prev.log and creates empty .log.
    REQUIRE(log.openFile(logPath.string()));
    REQUIRE(fs::exists(prevPath));
    REQUIRE(readFileText(prevPath).find("session-one-payload") != std::string::npos);
    REQUIRE(fs::file_size(logPath) == 0);
    log.closeFiles();

    // Session 3: reopening a 0-byte .log MUST NOT overwrite .prev.log.
    REQUIRE(fs::file_size(logPath) == 0);
    REQUIRE(log.openFile(logPath.string()));
    log.closeFiles();

    REQUIRE(fs::exists(prevPath));
    const std::string prevAfterEmptyReopen = readFileText(prevPath);
    REQUIRE(prevAfterEmptyReopen.find("session-one-payload") != std::string::npos);
}

TEST_CASE("Log: runtime size-cap rotation writes banner and populates prev log")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path logPath = dir.path / "capped.log";
    const fs::path prevPath = dir.path / "capped.prev.log";

    constexpr std::size_t kMaxBytes = 256;
    REQUIRE(log.openFile(logPath.string(), kMaxBytes));

    for (int i = 0; i < 12; ++i)
        APP_LOG_INFO("cap", "payload-line-%02d-abcdefghijklmnopqrstuvwxyz", i);

    log.closeFiles();

    REQUIRE(fs::exists(prevPath));
    REQUIRE(fs::file_size(prevPath) > 0);
    REQUIRE(fs::exists(logPath));

    const std::string current = readFileText(logPath);
    const std::string prev = readFileText(prevPath);
    REQUIRE(current.find("--- log rotated ---") != std::string::npos);
    REQUIRE(current.find("payload-line-11-") != std::string::npos);
    REQUIRE(prev.find("payload-line-") != std::string::npos);
}

TEST_CASE("Log: dual-sink mirror writes identical output and closes independently")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path primaryPath = dir.path / "primary.log";
    const fs::path mirrorPath = dir.path / "mirror.log";

    REQUIRE_FALSE(log.openFile(""));
    REQUIRE_FALSE(log.openMirrorFile(""));
    REQUIRE(log.primaryFd() == -1);
    REQUIRE(log.mirrorFd() == -1);

    REQUIRE(log.openFile(primaryPath.string()));
    REQUIRE(log.openMirrorFile(mirrorPath.string()));
    REQUIRE(log.primaryFd() >= 0);
    REQUIRE(log.mirrorFd() >= 0);
    REQUIRE(log.primaryFdAtomic()->load(std::memory_order_acquire) == log.primaryFd());
    REQUIRE(log.mirrorFdAtomic()->load(std::memory_order_acquire) == log.mirrorFd());

    APP_LOG_INFO("dual", "shared-line-1");
    APP_LOG_WARN("dual", "shared-line-2");
    APP_LOG_ERROR("dual", "shared-line-3");

    log.closeMirrorFile();
    REQUIRE(log.mirrorFd() == -1);
    REQUIRE(log.primaryFd() >= 0);

    const std::string mirrorSnapshot = readFileText(mirrorPath);
    const std::string primaryBeforeExtra = readFileText(primaryPath);
    REQUIRE(mirrorSnapshot == primaryBeforeExtra);
    REQUIRE(mirrorSnapshot.find("shared-line-1") != std::string::npos);
    REQUIRE(mirrorSnapshot.find("shared-line-2") != std::string::npos);
    REQUIRE(mirrorSnapshot.find("shared-line-3") != std::string::npos);

    // Subsequent writes go only to primary.
    APP_LOG_INFO("dual", "primary-only-line");
    log.closeFiles();
    REQUIRE(log.primaryFd() == -1);
    REQUIRE(log.mirrorFd() == -1);

    REQUIRE(readFileText(primaryPath).find("primary-only-line") != std::string::npos);
    REQUIRE(readFileText(mirrorPath).find("primary-only-line") == std::string::npos);
}

TEST_CASE("Log: syncIfDirty and WARN/ERROR immediate sync")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path logPath = dir.path / "sync.log";
    REQUIRE(log.openFile(logPath.string()));

    // Info marks dirty; syncIfDirty flushes and clears dirty flag.
    APP_LOG_INFO("sync", "info-before-sync");
    log.syncIfDirty();
    log.syncIfDirty(); // no-op when already clean
    REQUIRE(readFileText(logPath).find("info-before-sync") != std::string::npos);

    // WARN/ERROR triggers immediate sync path while file remains open.
    APP_LOG_WARN("sync", "warn-immediate-sync");
    REQUIRE(readFileText(logPath).find("WARN sync: warn-immediate-sync") != std::string::npos);

    APP_LOG_ERROR("sync", "error-immediate-sync");
    log.sync();
    REQUIRE(readFileText(logPath).find("ERROR sync: error-immediate-sync") != std::string::npos);

    log.closeFiles();
}

TEST_CASE("Log: realtime macros drain properly and count overflow drops")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path logPath = dir.path / "rt.log";
    REQUIRE(log.openFile(logPath.string()));

    APP_RTLOG("dsp", "rt-info-%d", 1);
    APP_RTLOG_WARN("dsp", "rt-warn-%d", 2);
    APP_RTLOG_ERROR("dsp", "rt-error-%d", 3);

    REQUIRE(log.drainRealtime() == 3);
    REQUIRE(log.drainRealtime() == 0);

    const std::string basicRt = readFileText(logPath);
    REQUIRE(basicRt.find("INFO dsp: rt-info-1") != std::string::npos);
    REQUIRE(basicRt.find("WARN dsp: rt-warn-2") != std::string::npos);
    REQUIRE(basicRt.find("ERROR dsp: rt-error-3") != std::string::npos);

    // Queue capacity is 256; pushing 300 messages must overflow and increment droppedRealtime().
    const std::uint64_t droppedBefore = log.droppedRealtime();
    constexpr int kBurst = 300;
    for (int i = 0; i < kBurst; ++i)
        APP_RTLOG("burst", "msg-%03d", i);

    const std::uint64_t droppedAfter = log.droppedRealtime();
    const std::uint64_t droppedDelta = droppedAfter - droppedBefore;
    REQUIRE(droppedDelta > 0);

    const int drained = log.drainRealtime();
    REQUIRE(drained > 0);
    REQUIRE(drained <= 256);
    REQUIRE(static_cast<std::uint64_t>(drained) + droppedDelta == static_cast<std::uint64_t>(kBurst));

    log.closeFiles();
}

TEST_CASE("Log: 64-line ring buffer and dumpRecentToFd ordering")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    // Invalid fd must be a safe no-op.
    log.dumpRecentToFd(-1);

    for (int i = 0; i < 80; ++i)
        APP_LOG_INFO("ring", "ring-marker-%02d", i);

    const fs::path dumpPath = dir.path / "recent.dump";
    const int fd = ::open(dumpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    REQUIRE(fd >= 0);
    log.dumpRecentToFd(fd);
    REQUIRE(::close(fd) == 0);

    const std::string dumped = readFileText(dumpPath);

    // First 16 lines (00..15) must have been evicted.
    for (int i = 0; i < 16; ++i)
    {
        char marker[32];
        std::snprintf(marker, sizeof marker, "ring-marker-%02d", i);
        REQUIRE(dumped.find(marker) == std::string::npos);
    }

    // Last 64 lines (16..79) must be present in strictly increasing order.
    std::size_t lastPos = 0;
    for (int i = 16; i < 80; ++i)
    {
        char marker[32];
        std::snprintf(marker, sizeof marker, "ring-marker-%02d", i);
        const std::size_t pos = dumped.find(marker);
        REQUIRE(pos != std::string::npos);
        if (i > 16)
            REQUIRE(pos > lastPos);
        lastPos = pos;
    }
}

TEST_CASE("Log: consecutive duplicate suppression collapses repeated warnings")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path logPath = dir.path / "dedup.log";
    REQUIRE(log.openFile(logPath.string()));

    for (int i = 0; i < 50; ++i)
        APP_LOG_WARN("dedup", "disk read-only");

    APP_LOG_INFO("dedup", "recovered");

    for (int i = 0; i < 5; ++i)
        APP_LOG_ERROR("dedup", "tail-err");

    log.closeFiles();

    const std::string content = readFileText(logPath);
    REQUIRE(countOccurrences(content, "disk read-only") == 1);
    REQUIRE(content.find("last message repeated 49 time(s)") != std::string::npos);
    REQUIRE(countOccurrences(content, "recovered") == 1);
    REQUIRE(countOccurrences(content, "tail-err") == 1);
    REQUIRE(content.find("last message repeated 4 time(s)") != std::string::npos);
}

TEST_CASE("Log: write failure closes sink and switches to RAM fallback")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path fbPath = dir.path / "ram" / "fallback.log";
    log.setFallbackPath(fbPath.string());
    REQUIRE_FALSE(log.fallbackActive());

    REQUIRE(log.openFile("/dev/full"));

    APP_LOG_INFO("io", "trigger-write-fail");
    REQUIRE(log.fallbackActive());

    APP_LOG_INFO("io", "after-fallback-line");
    REQUIRE(log.fallbackActive());

    log.closeFiles();
    REQUIRE_FALSE(log.fallbackActive());

    REQUIRE(fs::exists(fbPath));
    const std::string fbContent = readFileText(fbPath);
    REQUIRE(fbContent.find("switched to RAM fallback") != std::string::npos);
    REQUIRE(fbContent.find("after-fallback-line") != std::string::npos);
}
