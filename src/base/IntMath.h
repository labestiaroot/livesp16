// Integer remainders and step counts without a division where the answer is near at hand. The unit's Cortex-A9 has
// no divide instruction, so every `/` and `%` on integers there is a library routine, and a 64-bit one costs far
// more than the arithmetic around it. The audio path's per-block and per-voice sites use these instead.
#pragma once

#include <cstdint>

namespace base
{
template <typename T> constexpr T modNear(T a, T n) noexcept
{
    if (a >= 0 && a < n)
        return a;
    if (a >= n && a - n < n)
        return a - n;
    return a % n;
}

constexpr std::int64_t wrapNear(std::int64_t i, std::int64_t n) noexcept
{
    if (i >= 0 && i < n)
        return i;
    if (i >= n && i - n < n)
        return i - n;
    if (i < 0 && i + n >= 0)
        return i + n;
    return ((i % n) + n) % n;
}

constexpr double toDouble(std::int64_t v) noexcept
{
    return static_cast<double>(static_cast<std::int32_t>(v >> 32)) * 4294967296.0 +
           static_cast<double>(static_cast<std::uint32_t>(v));
}

class SteppedRemainder
{
public:
    constexpr std::int64_t at(std::int64_t frame, std::int64_t size, std::int64_t step) noexcept
    {
        if (size <= 0)
        {
            reset();
            return 0;
        }
        if (frame_ >= 0 && frame >= frame_ && frame - frame_ == step && size == size_ && step > 0 && step <= size)
        {
            at_ += step;
            if (at_ >= size)
                at_ -= size;
        }
        else
        {
            const std::int64_t rem = frame % size;
            at_ = rem < 0 ? rem + size : rem;
        }
        frame_ = frame;
        size_ = size;
        return at_;
    }

    constexpr std::int64_t wrap(std::int64_t index, std::int64_t size) const noexcept
    {
        if (size <= 0)
            return 0;
        if (frame_ >= 0 && size == size_ && index >= -size)
            return wrapNear(index - (frame_ - at_), size);
        const std::int64_t rem = index % size;
        return rem < 0 ? rem + size : rem;
    }

    constexpr void reset() noexcept
    {
        at_ = 0;
        frame_ = -1;
        size_ = 0;
    }

private:
    std::int64_t at_ = 0, frame_ = -1, size_ = 0;
};
} // namespace base
