#include "dsp/DelayLine.h"

#include "dsp/Interp.h"
#include "dsp/Vec.h"

#include <cmath>

namespace dsp
{
std::size_t DelayLine::prepare(int maxAge)
{
    cap_ = (maxAge > 1 ? maxAge : 1) + 4;
    storeL_ = std::make_unique<float[]>(static_cast<std::size_t>(cap_)); // rt-ok: message thread, prepare()
    storeR_ = std::make_unique<float[]>(static_cast<std::size_t>(cap_)); // rt-ok: message thread, prepare()
    bufL_ = storeL_.get();
    bufR_ = storeR_.get();
    w_ = filled_ = 0;
    return bytes();
}

void DelayLine::hardClear() noexcept
{
    if (cap_ > 0)
    {
        std::memset(bufL_, 0, sizeof(float) * static_cast<std::size_t>(cap_));
        std::memset(bufR_, 0, sizeof(float) * static_cast<std::size_t>(cap_));
    }
    w_ = filled_ = 0;
}

void DelayLine::writeBlock(const float* l, const float* r, int n) noexcept
{
    if (n <= 0 || cap_ <= 0 || l == nullptr || r == nullptr)
        return;
    int done = 0;
    while (done < n)
    {
        const int room = cap_ - w_;
        const int m = n - done < room ? n - done : room;
        vec::copy(bufL_ + w_, l + done, m);
        vec::copy(bufR_ + w_, r + done, m);
        done += m;
        w_ += m;
        if (w_ == cap_)
            w_ = 0;
    }
    filled_ = filled_ + n < cap_ ? filled_ + n : cap_;
}

void DelayLine::readLinear(float age, float& l, float& r) const noexcept
{
    if (! std::isfinite(age) || age < 0.0f || age > static_cast<float>(cap_))
    {
        l = 0.0f;
        r = 0.0f;
        return;
    }
    const int i = static_cast<int>(age);
    const float f = age - static_cast<float>(i);
    // Age i is the newer neighbour, i + 1 the older: the fraction moves towards the older sample.
    l = interp::linear(readL(i), readL(i + 1), f);
    r = interp::linear(readR(i), readR(i + 1), f);
}

void DelayLine::readHermite(float age, float& l, float& r) const noexcept
{
    if (! std::isfinite(age) || age < 0.0f || age > static_cast<float>(cap_))
    {
        l = 0.0f;
        r = 0.0f;
        return;
    }
    const int i = static_cast<int>(age);
    const float f = age - static_cast<float>(i);
    l = interp::hermite(readL(i - 1), readL(i), readL(i + 1), readL(i + 2), f);
    r = interp::hermite(readR(i - 1), readR(i), readR(i + 1), readR(i + 2), f);
}

void DelayLine::readBlock(float* l, float* r, int age, int n) const noexcept
{
    if (n <= 0 || l == nullptr || r == nullptr)
        return;
    if (cap_ <= 0 || age <= 0)
    {
        std::memset(l, 0, sizeof(float) * static_cast<std::size_t>(n));
        std::memset(r, 0, sizeof(float) * static_cast<std::size_t>(n));
        return;
    }
    const int validN = age < n ? age : n;
    int j = 0;
    if (age > filled_) // the oldest part of the block is older than the last clear: silence
    {
        const int z = age - filled_ < validN ? age - filled_ : validN;
        std::memset(l, 0, sizeof(float) * static_cast<std::size_t>(z));
        std::memset(r, 0, sizeof(float) * static_cast<std::size_t>(z));
        j = z;
    }
    if (j < validN)
    {
        int i = index(age - j);
        while (j < validN)
        {
            const int room = cap_ - i;
            const int m = validN - j < room ? validN - j : room;
            vec::copy(l + j, bufL_ + i, m);
            vec::copy(r + j, bufR_ + i, m);
            j += m;
            i += m;
            if (i == cap_)
                i = 0;
        }
    }
    if (validN < n)
    {
        const auto tail = static_cast<std::size_t>(n - validN);
        std::memset(l + validN, 0, sizeof(float) * tail);
        std::memset(r + validN, 0, sizeof(float) * tail);
    }
}
} // namespace dsp
