// Floating-point mode of the calling thread: denormals flushed to zero on every DSP thread (FPSCR.FZ on ARMv7 —
// which also makes VFP behave like NEON and avoids the Cortex-A9's slow denormal traps —, FPCR.FZ on AArch64,
// MXCSR FTZ|DAZ on x86-64).
#pragma once

#include <cstdint>

namespace base::os
{
void setDenormalsFlushToZero(bool on) noexcept;
bool denormalsFlushToZero() noexcept;
inline void enableFlushToZero() noexcept { setDenormalsFlushToZero(true); }
inline bool isFlushToZeroEnabled() noexcept { return denormalsFlushToZero(); }
inline constexpr bool kHasHardwareFlushToZero =
#if defined(__arm__) || defined(__aarch64__) || defined(__x86_64__)
    true;
#else
    false;
#endif

class ScopedDenormalsOff
{
public:
    ScopedDenormalsOff() noexcept : previous_(denormalsFlushToZero()) { setDenormalsFlushToZero(true); }
    ~ScopedDenormalsOff() { setDenormalsFlushToZero(previous_); }
    ScopedDenormalsOff(const ScopedDenormalsOff&) = delete;
    ScopedDenormalsOff& operator= (const ScopedDenormalsOff&) = delete;

private:
    bool previous_;
};

// Keeps the calling thread's denormal flush-to-zero / default-NaN mode across a third-party call (a CLAP plug-in):
// reads the mode on entry and writes the register back only if the callee changed it (zero-write fast path).
class KeepDenormalMode
{
public:
    KeepDenormalMode() noexcept : previous_(denormalsFlushToZero()) {}
    ~KeepDenormalMode() noexcept
    {
        if (denormalsFlushToZero() != previous_)
            setDenormalsFlushToZero(previous_);
    }
    KeepDenormalMode(const KeepDenormalMode&) = delete;
    KeepDenormalMode& operator= (const KeepDenormalMode&) = delete;

private:
    bool previous_;
};
} // namespace base::os
