// Real-time contract enforcement (threading.md: the audio thread never allocates, locks, logs or does I/O).
//
// - ScopedRealtimeThread marks the current thread as real-time for its lifetime (the audio callback opens one).
// - With APP_RT_CHECKS (host Debug preset, device debug builds), the global operator new/delete are replaced
//   (Realtime.cpp) and abort with a message when called on a marked thread. Unit tests run the engine under it.
// - tools/rt-lint.py flags allocation/lock/I/O calls in files compiled with APP_REALTIME_TU (the engine).
// - ScopedAllowAllocation is the explicit, greppable escape hatch (e.g. for a test that checks the hook itself).
#pragma once

#include <cstddef>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace core::rt
{
bool isRealtimeThread() noexcept;
std::size_t violationCount() noexcept; // allocations seen on real-time threads (when not aborting)
void setAbortOnViolation(bool) noexcept;

class ScopedRealtimeThread
{
public:
    ScopedRealtimeThread() noexcept;
    ~ScopedRealtimeThread();
    ScopedRealtimeThread(const ScopedRealtimeThread&) = delete;
    ScopedRealtimeThread& operator=(const ScopedRealtimeThread&) = delete;

private:
    bool previous_;
};

class ScopedAllowAllocation
{
public:
    ScopedAllowAllocation() noexcept;
    ~ScopedAllowAllocation();
    ScopedAllowAllocation(const ScopedAllowAllocation&) = delete;
    ScopedAllowAllocation& operator=(const ScopedAllowAllocation&) = delete;

private:
    bool previous_;
};

// Flush denormals to zero and enable Default NaN on this thread (tech-stack.md numerics policy, RED-08). On ARMv7
// this sets FPSCR.FZ (bit 24) and FPSCR.DN (bit 25), matching stock hardware FPSCR = 0x63000010 and preventing slow
// VFP denormal traps and NaN propagation in IIR/FDN filters.
void enableFlushToZero() noexcept;

// Lightweight RAII guard (noexcept, zero-allocation) saving the current thread's FPSCR (or FPCR / MXCSR),
// enabling FZ | DN on entry, and restoring the previous state on exit (e.g. around PluginAudioNode calls).
class ScopedVfpFtzGuard
{
public:
    ScopedVfpFtzGuard() noexcept
    {
#if defined(__arm__)
        unsigned fpscr = 0;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
        previous_ = fpscr;
        fpscr |= (1u << 24) | (1u << 25); // FZ | DN
        __asm__ volatile("vmsr fpscr, %0" : : "r"(fpscr));
#elif defined(__aarch64__)
        unsigned long fpcr = 0;
        __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
        previous_ = fpcr;
        fpcr |= (1ul << 24) | (1ul << 25); // FZ | DN
        __asm__ volatile("msr fpcr, %0" : : "r"(fpcr));
#elif defined(__x86_64__) || defined(_M_X64)
        previous_ = _mm_getcsr();
        _mm_setcsr(previous_ | 0x8040u); // FTZ | DAZ
#endif
    }

    ~ScopedVfpFtzGuard() noexcept
    {
#if defined(__arm__)
        __asm__ volatile("vmsr fpscr, %0" : : "r"(previous_));
#elif defined(__aarch64__)
        __asm__ volatile("msr fpcr, %0" : : "r"(previous_));
#elif defined(__x86_64__) || defined(_M_X64)
        _mm_setcsr(previous_);
#endif
    }

    ScopedVfpFtzGuard(const ScopedVfpFtzGuard&) = delete;
    ScopedVfpFtzGuard& operator=(const ScopedVfpFtzGuard&) = delete;
    ScopedVfpFtzGuard(ScopedVfpFtzGuard&&) = delete;
    ScopedVfpFtzGuard& operator=(ScopedVfpFtzGuard&&) = delete;

private:
#if defined(__aarch64__)
    unsigned long previous_ = 0;
#else
    unsigned previous_ = 0;
#endif
};
} // namespace core::rt
