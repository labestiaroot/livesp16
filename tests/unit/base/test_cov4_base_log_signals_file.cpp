// PR-COV-4 Pass 2 QA: base/ Log, Signals, File, Cpu coverage.
#include "base/Log.h"
#include "base/os/Cpu.h"
#include "base/os/File.h"
#include "base/os/Signals.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <pthread.h>
#include <span>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace
{
struct UniqueTempDir
{
    fs::path path;
    bool created = false;
    explicit UniqueTempDir(const char* tag)
    {
        static std::atomic<unsigned> seq{0};
        const auto n = seq.fetch_add(1, std::memory_order_relaxed);
        const std::string leaf =
            std::string("livesp16-cov4-base-") + tag + "-" + std::to_string(::getpid()) + "-" + std::to_string(n);
        path = fs::temp_directory_path() / leaf;
        std::error_code ec;
        created = fs::create_directory(path, ec);
    }
    ~UniqueTempDir()
    {
        if (created && ! path.empty())
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
    UniqueTempDir(const UniqueTempDir&) = delete;
    UniqueTempDir& operator=(const UniqueTempDir&) = delete;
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

struct PthreadSigmaskGuard
{
    sigset_t old{};
    bool saved = false;
    PthreadSigmaskGuard()
    {
        sigemptyset(&old);
        saved = (::pthread_sigmask(SIG_BLOCK, nullptr, &old) == 0);
    }
    ~PthreadSigmaskGuard()
    {
        if (saved)
            ::pthread_sigmask(SIG_SETMASK, &old, nullptr);
    }
    PthreadSigmaskGuard(const PthreadSigmaskGuard&) = delete;
    PthreadSigmaskGuard& operator=(const PthreadSigmaskGuard&) = delete;
};

struct SigactionGuard
{
    struct sigaction oldSegv
    {
    }, oldBus{}, oldIll{}, oldFpe{}, oldAbrt{};
    stack_t oldStack{};
    bool saved = false;
    SigactionGuard()
    {
        saved = (::sigaction(SIGSEGV, nullptr, &oldSegv) == 0 && ::sigaction(SIGBUS, nullptr, &oldBus) == 0 &&
                 ::sigaction(SIGILL, nullptr, &oldIll) == 0 && ::sigaction(SIGFPE, nullptr, &oldFpe) == 0 &&
                 ::sigaction(SIGABRT, nullptr, &oldAbrt) == 0 && ::sigaltstack(nullptr, &oldStack) == 0);
    }
    ~SigactionGuard()
    {
        if (! saved)
            return;
        base::os::CrashReporterConfig reset{};
        reset.stderrFd = 2;
        base::os::installCrashReporter(reset);
        ::sigaction(SIGSEGV, &oldSegv, nullptr);
        ::sigaction(SIGBUS, &oldBus, nullptr);
        ::sigaction(SIGILL, &oldIll, nullptr);
        ::sigaction(SIGFPE, &oldFpe, nullptr);
        ::sigaction(SIGABRT, &oldAbrt, nullptr);
        if ((oldStack.ss_flags & SS_DISABLE) != 0 || oldStack.ss_sp != nullptr)
            ::sigaltstack(&oldStack, nullptr);
    }
    SigactionGuard(const SigactionGuard&) = delete;
    SigactionGuard& operator=(const SigactionGuard&) = delete;
};
} // namespace

TEST_CASE("cov4 base: cold-start APP_RTLOG zero allocation", "[cov4][base][rt]")
{
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        APP_RTLOG("rt", "cold-start");
    }
    base::Log::instance().drainRealtime();
#if defined(APP_RT_CHECKS) && APP_RT_CHECKS
    CHECK(base::rt::violationCount() == before);
#else
    (void)before;
#endif
}

TEST_CASE("cov4 base: Log coverage", "[cov4][base][log]")
{
    UniqueTempDir dir("log");
    REQUIRE(dir.created);
    LogStateGuard guard;
    auto& log = base::Log::instance();

    log.setLevel(base::LogLevel::Debug);
    CHECK(log.level() == base::LogLevel::Debug);
    log.setLevel(base::LogLevel::Info);

    log.setStderr(false);
    log.setStderr(true);
    log.setStderr(false);

    CHECK_FALSE(log.openFile(""));
    CHECK_FALSE(log.openMirrorFile(""));
    CHECK_FALSE(log.openFile((dir.path / "missing" / "x.log").string()));
    CHECK_FALSE(log.openMirrorFile((dir.path / "missing" / "m.log").string()));
    CHECK(log.primaryFd() == -1);
    CHECK(log.mirrorFd() == -1);

    const fs::path txtLog = dir.path / "session.txt";
    const fs::path txtPrev = dir.path / "session.txt.prev";
    REQUIRE(log.openFile(txtLog.string()));
    APP_LOG_INFO("edge", "first-session-txt");
    log.closeFiles();
    REQUIRE(log.openFile(txtLog.string()));
    REQUIRE(fs::exists(txtPrev));
    CHECK(readFileText(txtPrev).find("first-session-txt") != std::string::npos);

    const std::string longPayload(1400, 'Z');
    APP_LOG_INFO("long", "%s", longPayload.c_str());
    const fs::path dumpPath = dir.path / "ring-trunc.dump";
    const int dumpFd = ::open(dumpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    REQUIRE(dumpFd >= 0);
    log.dumpRecentToFd(dumpFd);
    REQUIRE(::close(dumpFd) == 0);
    const std::string dumped = readFileText(dumpPath);
    REQUIRE_FALSE(dumped.empty());
    CHECK(dumped.back() == '\n');
    CHECK(dumped.size() <= base::Log::kRingLineBytes);

    log.dumpRecentToFd(-1);

    log.write(base::LogLevel::Info, nullptr, nullptr);
    log.realtime(base::LogLevel::Info, nullptr, nullptr);
    CHECK(log.drainRealtime() == 1);

    APP_LOG_WARN("dup", "repeated-before-sync");
    APP_LOG_WARN("dup", "repeated-before-sync");
    log.sync();
    const fs::path truncLog = dir.path / "trunc.log";
    REQUIRE(log.openFile(truncLog.string()));
    CHECK(readFileText(txtLog).find("last message repeated 1 time(s)") != std::string::npos);

    const fs::path fbPath = dir.path / "fb" / "fallback.log";
    log.setFallbackPath(fbPath.string());
    REQUIRE(fs::create_directories(fbPath.parent_path()));
    CHECK(log.openFile(fbPath.string()));
    CHECK_FALSE(log.fallbackActive());
    log.closeFiles();

    log.setFallbackPath("");
    REQUIRE(log.openFile((dir.path / "ok.log").string()));

    log.setLevel(base::LogLevel::Warn);
    log.realtime(base::LogLevel::Info, "rt", "filtered-below-warn");
    CHECK(log.drainRealtime() == 0);
    log.realtime(base::LogLevel::Error, nullptr, nullptr);
    CHECK(log.drainRealtime() == 1);
    log.setLevel(base::LogLevel::Info);

    const std::uint64_t beforeDropped = log.droppedRealtime();
    constexpr int kBurst = 300;
    for (int i = 0; i < kBurst; ++i)
        log.realtime(base::LogLevel::Info, "rt", "overflow-%d", i);
    const std::uint64_t droppedDelta = log.droppedRealtime() - beforeDropped;
    const int drained = log.drainRealtime();
    CHECK(droppedDelta > 0);
    CHECK(static_cast<std::uint64_t>(drained) + droppedDelta == static_cast<std::uint64_t>(kBurst));

    APP_LOG_INFO("c", "before-close");
    APP_LOG_INFO("c", "before-close");
    log.closeFiles();
    CHECK(readFileText(dir.path / "ok.log").find("last message repeated 1 time(s)") != std::string::npos);
}

TEST_CASE("cov4 base: Signals TerminationRequests", "[cov4][base][signals]")
{
    PthreadSigmaskGuard maskGuard;
    base::os::TerminationRequests tr;
    CHECK(tr.valid());
    CHECK(tr.nativeHandle() >= 0);
    CHECK(tr.consume() == 0);
    REQUIRE(::pthread_kill(::pthread_self(), SIGHUP) == 0);
    CHECK(tr.consume() == SIGHUP);
    CHECK(tr.consume() == 0);
}

TEST_CASE("cov4 base: Signals installCrashReporter and writeTerminateReport", "[cov4][base][signals]")
{
    SigactionGuard sigGuard;
    UniqueTempDir dir("signals");
    REQUIRE(dir.created);

    const fs::path pLog = dir.path / "primary.log";
    const fs::path mLog = dir.path / "mirror.log";
    const fs::path sErr = dir.path / "stderr.log";
    const fs::path mirrorCrashPath = dir.path / "mirror.crash";
    const std::string mirrorCrashStr = mirrorCrashPath.string();
    const int pfd = ::open(pLog.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    const int mfd = ::open(mLog.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    const int efd = ::open(sErr.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    REQUIRE(pfd >= 0);
    REQUIRE(mfd >= 0);
    REQUIRE(efd >= 0);

    std::atomic<int> primaryAtomic{pfd};
    std::atomic<int> mirrorAtomic{mfd};

    const char* phase = "PHASE";
    std::atomic<const char*> screen{"SCREEN"};

    const std::string longVersion(80, 'V');
    const std::string longPath(520, 'P');

    base::os::CrashReporterConfig cfg{};
    cfg.stderrFd = efd;
    cfg.version = longVersion.c_str();
    cfg.phase = &phase;
    cfg.screen = &screen;
    cfg.primaryLogFd = &primaryAtomic;
    cfg.mirrorLogFd = &mirrorAtomic;
    cfg.primaryCrashPath = longPath.c_str();
    cfg.mirrorCrashPath = mirrorCrashStr.c_str();
    cfg.dumpRecent = [](int fd) noexcept
    {
        constexpr char kMarker[] = "RECENTMARKER\n";
        [[maybe_unused]] const ssize_t w = ::write(fd, kMarker, sizeof(kMarker) - 1);
    };

    base::os::installCrashReporter(cfg);
    base::os::writeTerminateReport("REASON");

    const std::string primaryContent = readFileText(pLog);
    CHECK(primaryContent.find("LIVESP16 TERMINATE REPORT") != std::string::npos);
    CHECK(primaryContent.find(std::string(63, 'V')) != std::string::npos);
    CHECK(primaryContent.find(std::string(64, 'V')) == std::string::npos);
    CHECK(primaryContent.find("REASON") != std::string::npos);
    CHECK(primaryContent.find("PHASE") != std::string::npos);
    CHECK(primaryContent.find("SCREEN") != std::string::npos);
    CHECK(primaryContent.find("RECENTMARKER") != std::string::npos);

    CHECK(readFileText(mLog).find("LIVESP16 TERMINATE REPORT") != std::string::npos);
    CHECK(readFileText(mirrorCrashPath).find("LIVESP16 TERMINATE REPORT") != std::string::npos);

    // Dedup when primary/mirror fds and paths match stderr/primary.
    const fs::path dedupCrash = dir.path / "dedup.crash";
    const std::string dedupCrashStr = dedupCrash.string();
    std::atomic<int> sameFd{efd};
    base::os::CrashReporterConfig dedupCfg{};
    dedupCfg.stderrFd = efd;
    dedupCfg.primaryLogFd = &sameFd;
    dedupCfg.mirrorLogFd = &sameFd;
    dedupCfg.primaryCrashPath = dedupCrashStr.c_str();
    dedupCfg.mirrorCrashPath = dedupCrashStr.c_str();
    base::os::installCrashReporter(dedupCfg);
    base::os::writeTerminateReport("DEDUP");
    const std::string dedupText = readFileText(dedupCrash);
    const auto first = dedupText.find("DEDUP");
    REQUIRE(first != std::string::npos);
    CHECK(dedupText.find("DEDUP", first + 1) == std::string::npos);

    base::os::CrashReporterConfig nullCfg{};
    nullCfg.stderrFd = -1;
    base::os::installCrashReporter(nullCfg);
    base::os::writeTerminateReport(nullptr);

    const fs::path p2 = dir.path / "second.log";
    const int fd2 = ::open(p2.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    REQUIRE(fd2 >= 0);
    const char* ctx = "CTX";
    base::os::installCrashReporter(fd2, &ctx);
    base::os::writeTerminateReport("R2");
    CHECK(readFileText(p2).find("LIVESP16 TERMINATE REPORT") != std::string::npos);

    ::close(pfd);
    ::close(mfd);
    ::close(efd);
    ::close(fd2);
}

TEST_CASE("cov4 base: Signals forked crash report", "[cov4][base][signals]")
{
    UniqueTempDir dir("forkcrash");
    REQUIRE(dir.created);
    const fs::path crashPath = dir.path / "crash.txt";
    const std::string crashStr = crashPath.string();

    std::fflush(nullptr);
    const pid_t pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0)
    {
        struct rlimit rl
        {
            0, 0
        };
        ::setrlimit(RLIMIT_CORE, &rl);
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, SIGABRT);
        ::sigprocmask(SIG_UNBLOCK, &unblock, nullptr);
        const char* phase = "PHASE";
        std::atomic<const char*> screen{"SCREEN"};
        base::os::CrashReporterConfig cfg{};
        cfg.stderrFd = -1;
        cfg.version = "v";
        cfg.phase = &phase;
        cfg.screen = &screen;
        cfg.primaryCrashPath = crashStr.c_str();
        cfg.dumpRecent = [](int fd) noexcept
        {
            constexpr char kMarker[] = "FORK_RECENT_MARKER\n";
            [[maybe_unused]] const ssize_t w = ::write(fd, kMarker, sizeof(kMarker) - 1);
        };
        base::os::installCrashReporter(cfg);
        ::raise(SIGABRT);
        ::_exit(127);
    }

    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    CHECK(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGABRT);

    const std::string content = readFileText(crashPath);
    CHECK(content.find("LIVESP16 CRASH REPORT") != std::string::npos);
    CHECK(content.find("SIGABRT") != std::string::npos);
    CHECK(content.find("si_code") != std::string::npos);
    CHECK(content.find("si_addr") != std::string::npos);
    CHECK(content.find("phase: PHASE") != std::string::npos);
    CHECK(content.find("screen: SCREEN") != std::string::npos);
    CHECK(content.find("--- recent log lines ---") != std::string::npos);
    CHECK(content.find("FORK_RECENT_MARKER") != std::string::npos);
}

TEST_CASE("cov4 base: File coverage", "[cov4][base][file]")
{
    UniqueTempDir dir("file");
    REQUIRE(dir.created);

    const fs::path f1 = dir.path / "data.bin";
    const std::vector<std::byte> data{std::byte{1}, std::byte{2}, std::byte{3}};
    REQUIRE(base::os::writeFileSynced(f1.string(), std::span<const std::byte>(data)).ok());
    auto read = base::os::readFile(f1.string());
    REQUIRE(read.ok());
    CHECK(read.value() == data);

    const std::vector<std::byte> big(70000, std::byte{7});
    REQUIRE(base::os::writeFileSynced((dir.path / "big.bin").string(), std::span<const std::byte>(big)).ok());
    auto readBig = base::os::readFile((dir.path / "big.bin").string());
    REQUIRE(readBig.ok());
    CHECK(readBig.value().size() == big.size());

    auto exact = base::os::readFile(f1.string(), 3);
    REQUIRE(exact.ok());
    CHECK(exact.value().size() == 3);
    CHECK_FALSE(base::os::readFile(f1.string(), 2).ok());

    CHECK(base::os::syncFile(f1.string()).ok());
    CHECK(base::os::syncDirectory(dir.path.string()).ok());
    CHECK_FALSE(base::os::syncFile((dir.path / "missing.bin").string()).ok());
    CHECK_FALSE(base::os::syncDirectory((dir.path / "missing-dir").string()).ok());
    CHECK_FALSE(base::os::syncDirectory(f1.string()).ok());

    const fs::path f2 = dir.path / "dest.bin";
    REQUIRE(base::os::writeFileSynced((dir.path / "src.bin").string(), std::span<const std::byte>(data)).ok());
    CHECK(base::os::replaceFile((dir.path / "src.bin").string(), f2.string()).ok());
    CHECK(fs::exists(f2));
    CHECK_FALSE(fs::exists(dir.path / "src.bin"));
    CHECK_FALSE(base::os::replaceFile((dir.path / "no-src.bin").string(), f2.string()).ok());

    CHECK(base::os::freeBytes(dir.path.string()).ok());
    CHECK_FALSE(base::os::freeBytes((dir.path / "nope").string()).ok());
    const auto vi1 = base::os::volumeId(dir.path.string());
    const auto vi2 = base::os::volumeId(f2.string());
    REQUIRE(vi1.ok());
    REQUIRE(vi2.ok());
    CHECK(vi1.value() == vi2.value());
    CHECK_FALSE(base::os::volumeId((dir.path / "nope").string()).ok());

    CHECK_FALSE(base::os::syncStdioFile(nullptr));
    const fs::path sf = dir.path / "stdio.txt";
    std::FILE* f = std::fopen(sf.c_str(), "w");
    REQUIRE(f != nullptr);
    std::fputs("hi", f);
    CHECK(base::os::syncStdioFile(f));
    std::fclose(f);

    CHECK_FALSE(
        base::os::writeFileSynced((dir.path / "missing-dir" / "x.bin").string(), std::span<const std::byte>(data))
            .ok());
    CHECK_FALSE(base::os::readFile((dir.path / "nope.bin").string()).ok());
}

TEST_CASE("cov4 base: MappedFile FolderLock InputFile", "[cov4][base][file]")
{
    UniqueTempDir dir("mapped");
    REQUIRE(dir.created);

    const fs::path emptyFile = dir.path / "empty.bin";
    {
        std::ofstream out(emptyFile, std::ios::binary);
    }
    auto me = base::os::MappedFile::open(emptyFile.string());
    REQUIRE(me.ok());
    CHECK(me.value().bytes().empty());
    base::os::MappedFile moved = std::move(me.value());
    CHECK(moved.bytes().empty());

    const fs::path nonEmpty = dir.path / "ne.bin";
    const std::vector<std::byte> nd{std::byte{9}, std::byte{8}};
    REQUIRE(base::os::writeFileSynced(nonEmpty.string(), std::span<const std::byte>(nd)).ok());
    auto mn1 = base::os::MappedFile::open(nonEmpty.string());
    auto mn2 = base::os::MappedFile::open(nonEmpty.string());
    REQUIRE(mn1.ok());
    REQUIRE(mn2.ok());
    CHECK(mn1.value().bytes().size() == 2);
    CHECK(mn1.value().bytes()[0] == std::byte{9});
    mn1.value() = std::move(mn2.value()); // exercises munmap on live destination
    CHECK(mn1.value().bytes().size() == 2);
    CHECK(mn2.value().bytes().empty());
    CHECK_FALSE(base::os::MappedFile::open((dir.path / "missing.bin").string()).ok());

    base::os::FolderLock fl;
    CHECK_FALSE(fl.held());
    CHECK_FALSE(base::os::FolderLock::acquire((dir.path / "missing-dir").string()).ok());
    CHECK_FALSE(base::os::FolderLock::acquire(nonEmpty.string()).ok());
    {
        auto acq = base::os::FolderLock::acquire(dir.path.string());
        REQUIRE(acq.ok());
        base::os::FolderLock lock = std::move(acq.value());
        CHECK(lock.held());

        auto acq2 = base::os::FolderLock::acquire(dir.path.string());
        REQUIRE_FALSE(acq2.ok());
        CHECK(acq2.error().message.find("in use") != std::string::npos);

        base::os::FolderLock lock2;
        lock2 = std::move(lock);
        CHECK_FALSE(lock.held());
        CHECK(lock2.held());
    }
    auto reacquired = base::os::FolderLock::acquire(dir.path.string());
    CHECK(reacquired.ok());

    base::os::InputFile inf;
    CHECK_FALSE(inf.valid());
    CHECK(inf.size() == 0);
    CHECK(inf.read(0, nullptr, 4) == 0);
    auto opened = base::os::InputFile::open(nonEmpty.string(), true);
    auto openedNoSeq = base::os::InputFile::open(nonEmpty.string(), false);
    REQUIRE(opened.ok());
    REQUIRE(openedNoSeq.ok());
    base::os::InputFile in = std::move(opened.value());
    CHECK(in.valid());
    CHECK(in.size() == 2);
    std::array<unsigned char, 4> buf{};
    buf.fill(0xAA);
    CHECK(in.read(-1, buf.data(), 2) == 0);
    CHECK(in.read(2, buf.data(), 2) == 0);
    CHECK(in.read(0, nullptr, 2) == 0);
    CHECK(in.read(0, buf.data(), 0) == 0);
    CHECK(in.read(1, buf.data(), 4) == 1);
    CHECK(buf[0] == 8);
    CHECK(buf[1] == 0xAA);
    CHECK(in.read(0, buf.data(), 2) == 2);
    CHECK(buf[0] == 9);
    CHECK(buf[2] == 0xAA);
    in.releaseCache();
    CHECK_FALSE(base::os::InputFile::open(dir.path.string()).ok());
    CHECK_FALSE(base::os::InputFile::open((dir.path / "missing.bin").string()).ok());
    base::os::InputFile in2 = std::move(openedNoSeq.value());
    in2 = std::move(in); // closes previous open fd
    CHECK_FALSE(in.valid());
    CHECK(in2.valid());
}

TEST_CASE("cov4 base: Cpu coverage", "[cov4][base][cpu]")
{
    const std::string maxU64 = "18446744073709551615";
    {
        const auto s = base::os::parseProcStat("cpu " + maxU64 + " 0 0 0\n");
        CHECK(s.aggBusy == std::numeric_limits<std::uint64_t>::max());
    }
    {
        const auto s = base::os::parseProcStat("cpu 18446744073709551616 0 0 0\n");
        CHECK(s.aggBusy == 0);
        CHECK(s.aggTotal == 0);
    }
    {
        const auto s = base::os::parseProcStat("cpu 1 18446744073709551616 2 3\n");
        CHECK(s.aggBusy == 0);
    }
    {
        const auto s = base::os::parseProcStat("cpu 1 2 18446744073709551616 3\n");
        CHECK(s.aggBusy == 0);
    }
    {
        // Columns 0..3 (1,2,3,4) parse cleanly before column 4 (iowait) overflows and stops the loop.
        const auto s = base::os::parseProcStat("cpu 1 2 3 4 18446744073709551616\n");
        CHECK(s.aggBusy == 6);
        CHECK(s.aggTotal == 10);
    }
    {
        const auto s = base::os::parseProcStat("cpu18446744073709551616 1 2 3 4\n");
        CHECK(s.count == 0);
    }
    {
        const auto s = base::os::parseProcStat("cpu 001 002 003 004\n");
        CHECK(s.aggBusy == 6);
        CHECK(s.aggTotal == 10);
    }
    {
        const auto s = base::os::parseProcStat("cpu0 123abc 2 3 4\n");
        CHECK(s.count == 0);
    }
    {
        const auto s = base::os::parseProcStat("cpu 1 2 3 4 garbage\n");
        CHECK(s.aggBusy == 6);
        CHECK(s.aggTotal == 10);
    }
    {
        const auto s = base::os::parseProcStat("cpu 1 2 3 4 5 6 7 8\n");
        CHECK(s.aggBusy == 1 + 2 + 3 + 6 + 7 + 8);
        CHECK(s.aggTotal == s.aggBusy + 4 + 5);
    }
    {
        const auto s = base::os::parseProcStat("cpu0 " + maxU64 + " 0 0 0\n");
        CHECK(s.count == 1);
        CHECK(s.busy[0] == std::numeric_limits<std::uint64_t>::max());
    }
    {
        const auto s = base::os::parseProcStat("cpu0 18446744073709551616 0 0 0\n");
        CHECK(s.count == 0);
    }

    {
        const base::os::ProcStatSample prev{}, cur{};
        const auto loads = base::os::computeCoreLoads(prev, cur);
        CHECK(loads.count == 0);
        CHECK(loads.overall == 0);
    }
    {
        const auto prev = base::os::parseProcStat("cpu 10 0 0 90\ncpu0 1 0 0 9\n");
        const auto cur = base::os::parseProcStat("cpu 20 0 0 80\ncpu0 2 0 0 8\n");
        const auto loads = base::os::computeCoreLoads(prev, cur);
        CHECK(loads.count == 1);
        CHECK(loads.overall == 0);
        CHECK(loads.percent[0] == 0);
    }
    {
        // Per-core average fallback when aggTotal == 0, plus clamping and backward counter guards.
        base::os::ProcStatSample prev{};
        base::os::ProcStatSample cur{};
        prev.count = 2;
        cur.count = 3;
        prev.busy = {10, 50, 0};
        prev.total = {100, 100, 0};
        cur.busy = {60, 40, 0}; // core 0: 50% (db=50, dt=100), core 1: backward busy -> 0%
        cur.total = {200, 200, 0};
        const auto loads = base::os::computeCoreLoads(prev, cur);
        CHECK(loads.count == 2);
        CHECK(loads.percent[0] == 50);
        CHECK(loads.percent[1] == 0);
        CHECK(loads.overall == 25);

        // curBusy - prevBusy > dt clamps to 100%.
        cur.busy[0] = 500;
        const auto clamped = base::os::computeCoreLoads(prev, cur);
        CHECK(clamped.percent[0] == 100);

        // Backward aggregate total leaves overall at 0.
        prev.aggTotal = 200;
        cur.aggTotal = 100;
        CHECK(base::os::computeCoreLoads(prev, cur).overall == 0);
    }

    CHECK(base::os::coreCount() >= 1);
    CHECK(base::os::coreCount() <= 64);
    CHECK(base::os::onlineCoreCount() >= 1);
    CHECK(base::os::onlineCoreCount() <= 64);
    const auto f = base::os::cpuFeatures();
    (void)f;
    const auto t1 = base::os::stampNs();
    const auto t2 = base::os::stampNs();
    CHECK(t1 >= 0);
    CHECK(t2 >= t1);
}
