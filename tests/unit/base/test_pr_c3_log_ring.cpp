// PR-C3 Log ring reset: openFile() clears ringSeq_ and the crash ring cleanly.
#include "base/Log.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    fs::path path;
    TempDir()
    {
        static std::atomic<unsigned> seq {0};
        path = fs::path("/tmp") / ("livesp16-test-logring-" + std::to_string(::getpid()) + "-" + std::to_string(seq.fetch_add(1)));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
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
    LogStateGuard& operator=(const LogStateGuard&) = delete;
};

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}
} // namespace

TEST_CASE("pr_c3.log.ring.openFile.clears.ring", "[base][log][pr_c3]")
{
    TempDir dir;
    LogStateGuard guard;
    auto& log = base::Log::instance();

    for (int i = 0; i < 80; ++i)
        APP_LOG_INFO("ring", "old-marker-%02d", i);

    const fs::path dump1 = dir.path / "before.dump";
    const int fd1 = ::open(dump1.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    REQUIRE(fd1 >= 0);
    log.dumpRecentToFd(fd1);
    REQUIRE(::close(fd1) == 0);
    CHECK(readFileText(dump1).find("old-marker-79") != std::string::npos);

    const fs::path logPath = dir.path / "fresh.log";
    REQUIRE(log.openFile(logPath.string()));

    const fs::path dump2 = dir.path / "after.dump";
    const int fd2 = ::open(dump2.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    REQUIRE(fd2 >= 0);
    log.dumpRecentToFd(fd2);
    REQUIRE(::close(fd2) == 0);
    const std::string after = readFileText(dump2);
    CHECK(after.find("old-marker-00") == std::string::npos);
    CHECK(after.find("old-marker-79") == std::string::npos);

    log.closeFiles();
}