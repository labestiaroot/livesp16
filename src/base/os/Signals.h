// Process signals: a pollable "please terminate" (SIGTERM/SIGINT/SIGHUP) for the main loop to save and exit cleanly,
// and a crash hook that writes a short, async-signal-safe report to an already open file descriptor.
#pragma once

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

// On SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT: writes "crash: signal N\n" and `context` (a static string the program
// keeps current, e.g. the active screen) to `fd`, syncs it, then lets the default action run.
void installCrashReporter(int fd, const char* const* context) noexcept;
} // namespace base::os
