#include "base/os/Signals.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <fcntl.h>
#include <initializer_list>
#include <sys/signalfd.h>
#include <ucontext.h>
#include <unistd.h>

namespace base::os
{
TerminationRequests::TerminationRequests() noexcept
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGHUP);
    // Blocked in this thread; threads created afterwards inherit the mask, so only the signalfd sees them.
    if (::pthread_sigmask(SIG_BLOCK, &set, nullptr) == 0)
        handle_ = ::signalfd(-1, &set, SFD_NONBLOCK | SFD_CLOEXEC);
}

TerminationRequests::~TerminationRequests()
{
    if (handle_ >= 0)
        ::close(handle_);
}

int TerminationRequests::consume() noexcept
{
    signalfd_siginfo info {};
    if (handle_ < 0 || ::read(handle_, &info, sizeof info) != static_cast<ssize_t>(sizeof info))
        return 0;
    return static_cast<int>(info.ssi_signo);
}

namespace
{
alignas(16) unsigned char gAltStack[32768] {};
char gVersion[64] {};
char gPrimaryCrashPath[512] {};
char gMirrorCrashPath[512] {};
int gStderrFd = 2;
const char* const* gPhase = nullptr;
const std::atomic<const char*>* gScreen = nullptr;
const std::atomic<int>* gPrimaryLogFd = nullptr;
const std::atomic<int>* gMirrorLogFd = nullptr;
void (*gDumpRecent)(int fd) noexcept = nullptr;
std::atomic<int> gCrashing {0};
bool gAltStackInstalled = false;

template <std::size_t N>
void copyCStr(char (&dst)[N], const char* src) noexcept
{
    if (src == nullptr)
    {
        dst[0] = '\0';
        return;
    }
    std::size_t i = 0;
    while (i + 1 < N && src[i] != '\0')
    {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

bool cstrEqual(const char* a, const char* b) noexcept
{
    if (a == nullptr || b == nullptr)
        return a == b;
    std::size_t i = 0;
    while (a[i] != '\0' && b[i] != '\0')
    {
        if (a[i] != b[i])
            return false;
        ++i;
    }
    return a[i] == b[i];
}

void writeAll(int fd, const char* data, std::size_t len) noexcept
{
    if (fd < 0 || data == nullptr)
        return;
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

void writeStr(int fd, const char* s) noexcept
{
    if (fd < 0 || s == nullptr)
        return;
    std::size_t len = 0;
    while (s[len] != '\0')
        ++len;
    writeAll(fd, s, len);
}

void writeU64Dec(int fd, std::uint64_t v) noexcept
{
    char buf[32];
    std::size_t pos = sizeof buf;
    do
    {
        buf[--pos] = static_cast<char>('0' + (v % 10));
        v /= 10;
    } while (v != 0);
    writeAll(fd, buf + pos, sizeof buf - pos);
}

void writeI64Dec(int fd, std::int64_t v) noexcept
{
    if (v < 0)
    {
        writeAll(fd, "-", 1);
        const auto uv = static_cast<std::uint64_t>(-(v + 1)) + 1u;
        writeU64Dec(fd, uv);
    }
    else
    {
        writeU64Dec(fd, static_cast<std::uint64_t>(v));
    }
}

void writeHex(int fd, std::uint64_t v) noexcept
{
    static constexpr char kHex[] = "0123456789abcdef";
    char buf[20];
    std::size_t pos = sizeof buf;
    do
    {
        buf[--pos] = kHex[v & 0xfu];
        v >>= 4;
    } while (v != 0);
    buf[--pos] = 'x';
    buf[--pos] = '0';
    writeAll(fd, buf + pos, sizeof buf - pos);
}

const char* signalName(int sig) noexcept
{
    switch (sig)
    {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    default: return "UNKNOWN";
    }
}

std::int64_t monotonicSec() noexcept
{
    struct timespec ts {};
    if (::clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return static_cast<std::int64_t>(ts.tv_sec);
    return 0;
}

void writeCommonHeader(int fd, const char* banner, std::int64_t pid, std::int64_t uptimeSec) noexcept
{
    writeStr(fd, banner);
    writeStr(fd, "version: ");
    writeStr(fd, gVersion[0] != '\0' ? gVersion : "(unknown)");
    writeStr(fd, "\npid: ");
    writeI64Dec(fd, pid);
    writeStr(fd, "\nuptime_s: ");
    writeI64Dec(fd, uptimeSec);
    writeStr(fd, "\n");
}

void writePhaseAndScreen(int fd) noexcept
{
    const char* phaseStr = (gPhase != nullptr && *gPhase != nullptr) ? *gPhase : "(unknown)";
    const char* screenStr = "(unknown)";
    if (gScreen != nullptr)
    {
        const char* loaded = gScreen->load(std::memory_order_acquire);
        if (loaded != nullptr)
            screenStr = loaded;
    }
    writeStr(fd, "phase: ");
    writeStr(fd, phaseStr);
    writeStr(fd, "\nscreen: ");
    writeStr(fd, screenStr);
    writeStr(fd, "\n");
}

void writeRecentLines(int fd) noexcept
{
    writeStr(fd, "--- recent log lines ---\n");
    if (gDumpRecent != nullptr)
        gDumpRecent(fd);
}

void writeCrashToFd(int fd, int sig, const siginfo_t* info, const void* uctx, std::int64_t pid,
                    std::int64_t uptimeSec) noexcept
{
    if (fd < 0)
        return;

    writeCommonHeader(fd, "=== LIVESP16 CRASH REPORT ===\n", pid, uptimeSec);

    writeStr(fd, "signal: ");
    writeI64Dec(fd, sig);
    writeStr(fd, " (");
    writeStr(fd, signalName(sig));
    writeStr(fd, ")\nsi_code: ");
    writeI64Dec(fd, info != nullptr ? static_cast<std::int64_t>(info->si_code) : 0);
    writeStr(fd, "\nsi_addr: ");
    writeHex(fd, info != nullptr ? reinterpret_cast<std::uintptr_t>(info->si_addr) : 0u);
    writeStr(fd, "\n");

    const auto* uc = static_cast<const ucontext_t*>(uctx);
    if (uc != nullptr)
    {
#if defined(__arm__)
        writeStr(fd, "regs: pc=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_pc));
        writeStr(fd, " lr=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_lr));
        writeStr(fd, " sp=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_sp));
        writeStr(fd, " fp=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_fp));
        writeStr(fd, " cpsr=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_cpsr));
        writeStr(fd, " r0=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_r0));
        writeStr(fd, " r1=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_r1));
        writeStr(fd, " r2=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_r2));
        writeStr(fd, " r3=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.arm_r3));
        writeStr(fd, "\n");
#elif defined(__x86_64__)
        writeStr(fd, "regs: rip=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.gregs[REG_RIP]));
        writeStr(fd, " rsp=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.gregs[REG_RSP]));
        writeStr(fd, " rbp=");
        writeHex(fd, static_cast<std::uint64_t>(uc->uc_mcontext.gregs[REG_RBP]));
        writeStr(fd, "\n");
#endif
    }

    writePhaseAndScreen(fd);
    writeRecentLines(fd);
    [[maybe_unused]] const int rc = ::fsync(fd);
}

void writeTerminateToFd(int fd, const char* reason, std::int64_t pid, std::int64_t uptimeSec) noexcept
{
    if (fd < 0)
        return;

    writeCommonHeader(fd, "=== LIVESP16 TERMINATE REPORT ===\n", pid, uptimeSec);
    writePhaseAndScreen(fd);
    writeStr(fd, "reason: ");
    writeStr(fd, reason != nullptr ? reason : "(unknown)");
    writeStr(fd, "\n");
    writeRecentLines(fd);
    [[maybe_unused]] const int rc = ::fsync(fd);
}

template <typename Fn>
void dispatchReport(Fn&& writeToFd) noexcept
{
    if (gStderrFd >= 0)
        writeToFd(gStderrFd);

    const int pfd = gPrimaryLogFd != nullptr ? gPrimaryLogFd->load(std::memory_order_acquire) : -1;
    if (pfd >= 0 && pfd != gStderrFd)
        writeToFd(pfd);

    const int mfd = gMirrorLogFd != nullptr ? gMirrorLogFd->load(std::memory_order_acquire) : -1;
    if (mfd >= 0 && mfd != gStderrFd && mfd != pfd)
        writeToFd(mfd);

    if (gPrimaryCrashPath[0] != '\0')
    {
        const int fd = ::open(gPrimaryCrashPath, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0)
        {
            writeToFd(fd);
            ::close(fd);
        }
    }

    if (gMirrorCrashPath[0] != '\0' && ! cstrEqual(gMirrorCrashPath, gPrimaryCrashPath))
    {
        const int fd = ::open(gMirrorCrashPath, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0)
        {
            writeToFd(fd);
            ::close(fd);
        }
    }
}

void onCrashInfo(int sig, siginfo_t* info, void* uctx) noexcept
{
    if (gCrashing.exchange(1, std::memory_order_acq_rel) != 0)
        ::_exit(128 + sig);

    const auto pid = static_cast<std::int64_t>(::getpid());
    const auto uptimeSec = monotonicSec();
    dispatchReport([&](int fd) noexcept { writeCrashToFd(fd, sig, info, uctx, pid, uptimeSec); });

    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    ::sigaction(sig, &dfl, nullptr);
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, sig);
    ::sigprocmask(SIG_UNBLOCK, &unblock, nullptr);
    ::raise(sig);
}
} // namespace

void installCrashReporter(const CrashReporterConfig& config) noexcept
{
    gStderrFd = config.stderrFd;
    copyCStr(gVersion, config.version);
    gPhase = config.phase;
    gScreen = config.screen;
    gPrimaryLogFd = config.primaryLogFd;
    gMirrorLogFd = config.mirrorLogFd;
    copyCStr(gPrimaryCrashPath, config.primaryCrashPath);
    copyCStr(gMirrorCrashPath, config.mirrorCrashPath);
    gDumpRecent = config.dumpRecent;
    gCrashing.store(0, std::memory_order_release);

    if (! gAltStackInstalled)
    {
        stack_t ss {};
        ss.ss_sp = gAltStack;
        ss.ss_size = sizeof gAltStack;
        ss.ss_flags = 0;
        if (::sigaltstack(&ss, nullptr) == 0)
            gAltStackInstalled = true;
    }

    struct sigaction sa {};
    sa.sa_sigaction = &onCrashInfo;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        ::sigaction(s, &sa, nullptr);
}

void installCrashReporter(int fd, const char* const* context) noexcept
{
    CrashReporterConfig config;
    config.stderrFd = fd;
    config.phase = context;
    installCrashReporter(config);
}

void writeTerminateReport(const char* reason) noexcept
{
    const auto pid = static_cast<std::int64_t>(::getpid());
    const auto uptimeSec = monotonicSec();
    dispatchReport([&](int fd) noexcept { writeTerminateToFd(fd, reason, pid, uptimeSec); });
}
} // namespace base::os
