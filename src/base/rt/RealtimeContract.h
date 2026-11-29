// Real-time contract enforcement (plan §2 rule 5: real-time threads never allocate, lock, log or do I/O).
//
// - ScopedRealtimeThread marks the current thread as real-time for its lifetime (the audio callback opens one).
// - With APP_RT_CHECKS (host Debug preset, device debug builds), the global operator new/delete are replaced
//   (Realtime.cpp) and abort with a message when called on a marked thread. Unit tests run the engine under it.
// - tools/lint/rt-lint.py flags allocation/lock/I/O calls in files marked real-time (the engine, dsp, fx).
// - ScopedAllowAllocation is the explicit, greppable escape hatch (e.g. for a test that checks the hook itself).
// - threadToken() is a cheap per-thread identity (no system call) for debug ownership checks (SpscQueue).
#pragma once

#include <cstddef>

namespace base::rt
{
bool isRealtimeThread() noexcept;
std::size_t violationCount() noexcept; // allocations seen on real-time threads (when not aborting)
void setAbortOnViolation(bool) noexcept;

inline const void* threadToken() noexcept
{
    thread_local char token;
    return &token;
}

class ScopedRealtimeThread
{
public:
    ScopedRealtimeThread() noexcept;
    ~ScopedRealtimeThread();
    ScopedRealtimeThread(const ScopedRealtimeThread&) = delete;
    ScopedRealtimeThread& operator= (const ScopedRealtimeThread&) = delete;

private:
    bool previous_;
};

class ScopedAllowAllocation
{
public:
    ScopedAllowAllocation() noexcept;
    ~ScopedAllowAllocation();
    ScopedAllowAllocation(const ScopedAllowAllocation&) = delete;
    ScopedAllowAllocation& operator= (const ScopedAllowAllocation&) = delete;

private:
    bool previous_;
};
} // namespace base::rt
