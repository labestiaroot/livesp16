// Process signals: a pollable "please terminate" (SIGTERM/SIGINT/SIGHUP) for the main loop to save and exit cleanly,
// and a crash hook that writes a short, async-signal-safe report to an already open file descriptor.
#pragma once

#include <atomic>

namespace base::os
{
class TerminationRequests
{
public:
    // Blocks SIGTERM, SIGINT and SIGHUP for the whole process (call before any thread starts) and makes them readable
    // through a pollable handle.
    TerminationRequests() noexcept;
    ~TerminationRequests();
    TerminationRequests(const TerminationRequests&) = delete;
    TerminationRequests& operator= (const TerminationRequests&) = delete;

    bool valid() const noexcept { return handle_ >= 0; }
    int nativeHandle() const noexcept { return handle_; }
    // The signal number received since the last call (0 if none); never blocks.
    int consume() noexcept;

private:
    int handle_ = -1;
};

struct CrashReporterConfig
{
    int stderrFd = 2;
    const char* version = "";
    const char* const* phase = nullptr;
    const std::atomic<const char*>* screen = nullptr;
    const std::atomic<int>* primaryLogFd = nullptr;
    const std::atomic<int>* mirrorLogFd = nullptr;
    const char* primaryCrashPath = nullptr;
    const char* mirrorCrashPath = nullptr;
    void (*dumpRecent)(int fd) noexcept = nullptr;
};

// On SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT: writes an async-signal-safe crash report (with registers, phase/screen,
// and recent log lines) to stderr, open log FDs, and dedicated crash files, then re-raises with SIG_DFL.
void installCrashReporter(const CrashReporterConfig& config) noexcept;
void installCrashReporter(int fd, const char* const* context) noexcept;

// Writes an async-signal-safe terminate report (e.g. from std::terminate) to the configured destinations.
void writeTerminateReport(const char* reason) noexcept;
} // namespace base::os
