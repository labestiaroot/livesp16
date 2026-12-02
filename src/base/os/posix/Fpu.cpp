// The FPU mode is a CPU-architecture matter, the same on every OS of that architecture.
#include "base/os/Fpu.h"

#if defined(__x86_64__)
 #include <xmmintrin.h>
#endif

namespace base::os
{
#if defined(__arm__)
namespace
{
unsigned readFpscr() noexcept
{
    unsigned v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}
void writeFpscr(unsigned v) noexcept { __asm__ volatile("vmsr fpscr, %0" : : "r"(v)); }
constexpr unsigned kFz = (1u << 24) | (1u << 25); // FPSCR.FZ (flush-to-zero) | FPSCR.DN (default NaN)
} // namespace
void setDenormalsFlushToZero(bool on) noexcept { writeFpscr(on ? (readFpscr() | kFz) : (readFpscr() & ~kFz)); }
bool denormalsFlushToZero() noexcept { return (readFpscr() & kFz) == kFz; }
#elif defined(__aarch64__)
namespace
{
unsigned long readFpcr() noexcept
{
    unsigned long v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return v;
}
void writeFpcr(unsigned long v) noexcept { __asm__ volatile("msr fpcr, %0" : : "r"(v)); }
constexpr unsigned long kFz = 1ul << 24;
} // namespace
void setDenormalsFlushToZero(bool on) noexcept { writeFpcr(on ? (readFpcr() | kFz) : (readFpcr() & ~kFz)); }
bool denormalsFlushToZero() noexcept { return (readFpcr() & kFz) != 0; }
#elif defined(__x86_64__)
namespace
{
constexpr unsigned kFtzDaz = 0x8040; // FTZ (bit 15) | DAZ (bit 6)
}
void setDenormalsFlushToZero(bool on) noexcept
{
    _mm_setcsr(on ? (_mm_getcsr() | kFtzDaz) : (_mm_getcsr() & ~kFtzDaz));
}
bool denormalsFlushToZero() noexcept { return (_mm_getcsr() & kFtzDaz) == kFtzDaz; }
#else
void setDenormalsFlushToZero(bool) noexcept {}
bool denormalsFlushToZero() noexcept { return false; }
#endif
} // namespace base::os
