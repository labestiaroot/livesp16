#include "base/Log.h"
#include "base/os/Signals.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define APP_TEST_ASAN_ACTIVE 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define APP_TEST_ASAN_ACTIVE 1
#endif
#endif

namespace fs = std::filesystem;

namespace
{
std::atomic<unsigned> gCrashDirSeq {0};

struct TempCrashDir
{
    fs::path path;

    TempCrashDir()
    {
        const auto seq = gCrashDirSeq.fetch_add(1, std::memory_order_relaxed);
        path = fs::path("/tmp") / ("livesp16-test-crash-" + std::to_string(::getpid()) + "-" + std::to_string(seq));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }

    ~TempCrashDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    TempCrashDir(const TempCrashDir&) = delete;
    TempCrashDir& operator= (const TempCrashDir&) = delete;
};

struct CrashStateGuard
{
    CrashStateGuard()
    {
        auto& log = base::Log::instance();
        log.closeFiles();
        log.setStderr(false);
        log.setLevel(base::LogLevel::Info);
    }

    ~CrashStateGuard()
    {
        base::os::CrashReporterConfig empty;
        empty.stderrFd = -1;
        base::os::installCrashReporter(empty);

        auto& log = base::Log::instance();
        log.closeFiles();
        log.setLevel(base::LogLevel::Info);
        log.setStderr(true);
    }

    CrashStateGuard(const CrashStateGuard&) = delete;
    CrashStateGuard& operator= (const CrashStateGuard&) = delete;
};

void dumpRecentCallback(int fd) noexcept
{
    base::Log::instance().dumpRecentToFd(fd);
}

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void runCrashSubprocessAndVerify(int sig, const char* expectedSigName)
{
    TempCrashDir dir;
    const fs::path primaryLog = dir.path / "primary.log";
    const fs::path mirrorLog = dir.path / "mirror.log";
    const fs::path primaryCrash = dir.path / "primary.crash.txt";
    const fs::path mirrorCrash = dir.path / "mirror.crash.txt";

    std::fflush(nullptr);
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);

    if (pid == 0)
    {
        auto& log = base::Log::instance();
        log.closeFiles();
        log.setStderr(false);
        log.setLevel(base::LogLevel::Info);
        if (! log.openFile(primaryLog.string()) || ! log.openMirrorFile(mirrorLog.string()))
            ::_exit(91);

        APP_LOG_INFO("crash", "ring-marker-alpha");
        APP_LOG_WARN("crash", "ring-marker-beta");

        static const char* phase = "running";
        static std::atomic<const char*> screen {"device.fx"};

        base::os::CrashReporterConfig cfg;
        cfg.stderrFd = -1;
        cfg.version = "0.0.1-test";
        cfg.phase = &phase;
        cfg.screen = &screen;
        cfg.primaryLogFd = log.primaryFdAtomic();
        cfg.mirrorLogFd = log.mirrorFdAtomic();
        cfg.primaryCrashPath = primaryCrash.c_str();
        cfg.mirrorCrashPath = mirrorCrash.c_str();
        cfg.dumpRecent = &dumpRecentCallback;

        base::os::installCrashReporter(cfg);
        ::raise(sig);
        ::_exit(92);
    }

    int status = 0;
    pid_t waited = -1;
    do
    {
        waited = ::waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);

    REQUIRE(waited == pid);
    REQUIRE(WIFSIGNALED(status));
    REQUIRE(WTERMSIG(status) == sig);

    const fs::path outputs[] = {primaryCrash, mirrorCrash, primaryLog, mirrorLog};
    for (const auto& file : outputs)
    {
        INFO("Checking output file: " << file.string());
        REQUIRE(fs::exists(file));
        const std::string text = readFileText(file);
        REQUIRE(text.find("=== LIVESP16 CRASH REPORT ===") != std::string::npos);
        REQUIRE(text.find("version: 0.0.1-test") != std::string::npos);
        REQUIRE(text.find(expectedSigName) != std::string::npos);
        REQUIRE(text.find("phase: running") != std::string::npos);
        REQUIRE(text.find("screen: device.fx") != std::string::npos);
        REQUIRE(text.find("regs:") != std::string::npos);
        REQUIRE(text.find("ring-marker-alpha") != std::string::npos);
        REQUIRE(text.find("ring-marker-beta") != std::string::npos);
    }
}
} // namespace

TEST_CASE("CrashReporter: clean run creates neither primary nor mirror crash files")
{
    TempCrashDir dir;
    CrashStateGuard guard;

    const fs::path primaryCrash = dir.path / "primary.crash.txt";
    const fs::path mirrorCrash = dir.path / "mirror.crash.txt";

    const char* phase = "running";
    std::atomic<const char*> screen {"device.fx"};

    base::os::CrashReporterConfig cfg;
    cfg.stderrFd = -1;
    cfg.version = "0.0.1-test";
    cfg.phase = &phase;
    cfg.screen = &screen;
    cfg.primaryCrashPath = primaryCrash.c_str();
    cfg.mirrorCrashPath = mirrorCrash.c_str();
    cfg.dumpRecent = &dumpRecentCallback;

    base::os::installCrashReporter(cfg);

    REQUIRE_FALSE(fs::exists(primaryCrash));
    REQUIRE_FALSE(fs::exists(mirrorCrash));
}

TEST_CASE("CrashReporter: SIGABRT subprocess writes crash report to crash files and open logs")
{
    runCrashSubprocessAndVerify(SIGABRT, "SIGABRT");
}

#if !defined(APP_TEST_ASAN_ACTIVE)
TEST_CASE("CrashReporter: SIGSEGV subprocess writes crash report to crash files and open logs")
{
    runCrashSubprocessAndVerify(SIGSEGV, "SIGSEGV");
}
#endif

TEST_CASE("CrashReporter: writeTerminateReport writes report and reason to both crash files")
{
    TempCrashDir dir;
    CrashStateGuard guard;
    auto& log = base::Log::instance();

    const fs::path primaryLog = dir.path / "term-primary.log";
    const fs::path mirrorLog = dir.path / "term-mirror.log";
    const fs::path primaryCrash = dir.path / "term-primary.crash.txt";
    const fs::path mirrorCrash = dir.path / "term-mirror.crash.txt";

    REQUIRE(log.openFile(primaryLog.string()));
    REQUIRE(log.openMirrorFile(mirrorLog.string()));
    APP_LOG_INFO("term", "terminate-ring-marker");

    const char* phase = "running";
    std::atomic<const char*> screen {"device.fx"};

    base::os::CrashReporterConfig cfg;
    cfg.stderrFd = -1;
    cfg.version = "0.0.1-test";
    cfg.phase = &phase;
    cfg.screen = &screen;
    cfg.primaryLogFd = log.primaryFdAtomic();
    cfg.mirrorLogFd = log.mirrorFdAtomic();
    cfg.primaryCrashPath = primaryCrash.c_str();
    cfg.mirrorCrashPath = mirrorCrash.c_str();
    cfg.dumpRecent = &dumpRecentCallback;

    base::os::installCrashReporter(cfg);
    base::os::writeTerminateReport("boom-unit-test");
    log.closeFiles();

    const fs::path outputs[] = {primaryCrash, mirrorCrash, primaryLog, mirrorLog};
    for (const auto& file : outputs)
    {
        INFO("Checking terminate output file: " << file.string());
        REQUIRE(fs::exists(file));
        const std::string text = readFileText(file);
        REQUIRE(text.find("=== LIVESP16 TERMINATE REPORT ===") != std::string::npos);
        REQUIRE(text.find("version: 0.0.1-test") != std::string::npos);
        REQUIRE(text.find("phase: running") != std::string::npos);
        REQUIRE(text.find("screen: device.fx") != std::string::npos);
        REQUIRE(text.find("reason: boom-unit-test") != std::string::npos);
        REQUIRE(text.find("terminate-ring-marker") != std::string::npos);
    }
}
