#include "base/rt/RealtimeContract.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace base::rt
{
namespace
{
thread_local bool realtimeThread = false;
thread_local bool allocationAllowed = false;
std::atomic<std::size_t> violations {0};
std::atomic<bool> abortOnViolation {true};
} // namespace

bool isRealtimeThread() noexcept { return realtimeThread && ! allocationAllowed; }
std::size_t violationCount() noexcept { return violations.load(); }
void setAbortOnViolation(bool on) noexcept { abortOnViolation.store(on); }

ScopedRealtimeThread::ScopedRealtimeThread() noexcept : previous_(realtimeThread) { realtimeThread = true; }
ScopedRealtimeThread::~ScopedRealtimeThread() { realtimeThread = previous_; }
ScopedAllowAllocation::ScopedAllowAllocation() noexcept : previous_(allocationAllowed) { allocationAllowed = true; }
ScopedAllowAllocation::~ScopedAllowAllocation() { allocationAllowed = previous_; }


#if APP_RT_CHECKS
void reportViolation(const char* what) noexcept
{
    violations.fetch_add(1);
    if (abortOnViolation.load())
    {
        // fputs does not allocate; this is the failure path anyway.
        std::fputs("REALTIME VIOLATION: ", stderr);
        std::fputs(what, stderr);
        std::fputs(" on a real-time thread\n", stderr);
        std::abort();
    }
}
#endif
} // namespace base::rt

#if APP_RT_CHECKS
// Debug allocator hook: every global allocation checks the thread's real-time flag.
void* operator new(std::size_t size)
{
    if (base::rt::isRealtimeThread())
        base::rt::reportViolation("operator new");
    if (void* p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    if (base::rt::isRealtimeThread())
        base::rt::reportViolation("operator new(nothrow)");
    return std::malloc(size ? size : 1);
}
void* operator new[](std::size_t size, const std::nothrow_t& t) noexcept { return ::operator new(size, t); }
void operator delete(void* p) noexcept
{
    if (p && base::rt::isRealtimeThread())
        base::rt::reportViolation("operator delete");
    std::free(p);
}
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
#endif
