#include "base/os/Signals.h"

#include <csignal>
#include <initializer_list>
#include <cstring>
#include <sys/signalfd.h>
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
int crashFd = -1;
const char* const* crashContext = nullptr;

void writeStr(const char* s) noexcept
{
    if (s == nullptr)
        return;
    [[maybe_unused]] const ssize_t n = ::write(crashFd, s, std::strlen(s));
}

void onCrash(int sig) noexcept
{
    char num[4] = {static_cast<char>('0' + sig / 10 % 10), static_cast<char>('0' + sig % 10), '\n', '\0'};
    writeStr("crash: signal ");
    writeStr(num);
    if (crashContext != nullptr && *crashContext != nullptr)
    {
        writeStr("context: ");
        writeStr(*crashContext);
        writeStr("\n");
    }
    ::fsync(crashFd);
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}
} // namespace

void installCrashReporter(int fd, const char* const* context) noexcept
{
    crashFd = fd;
    crashContext = context;
    struct sigaction sa {};
    sa.sa_handler = &onCrash;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        ::sigaction(s, &sa, nullptr);
}
} // namespace base::os
