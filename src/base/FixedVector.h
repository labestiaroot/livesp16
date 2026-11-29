// A vector with a fixed capacity and inline storage: no allocation, ever (usable on real-time threads).
#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <type_traits>

namespace base
{
template <typename T, std::size_t Capacity>
class FixedVector
{
    static_assert(std::is_trivially_destructible_v<T>, "FixedVector holds plain values");

public:
    constexpr bool push_back(const T& v) noexcept
    {
        if (size_ == Capacity)
            return false;
        items_[size_++] = v;
        return true;
    }
    constexpr void pop_back() noexcept
    {
        if (size_ > 0)
            --size_;
    }
    constexpr void clear() noexcept { size_ = 0; }
    // Removes element i by moving the last one into its place (order not kept).
    constexpr void eraseUnordered(std::size_t i) noexcept
    {
        if (i < size_)
            items_[i] = items_[--size_];
    }

    constexpr std::size_t size() const noexcept { return size_; }
    constexpr bool empty() const noexcept { return size_ == 0; }
    constexpr bool full() const noexcept { return size_ == Capacity; }
    static constexpr std::size_t capacity() noexcept { return Capacity; }

    constexpr T& operator[] (std::size_t i) noexcept { return items_[i]; }
    constexpr const T& operator[] (std::size_t i) const noexcept { return items_[i]; }
    constexpr T* begin() noexcept { return items_.data(); }
    constexpr T* end() noexcept { return items_.data() + size_; }
    constexpr const T* begin() const noexcept { return items_.data(); }
    constexpr const T* end() const noexcept { return items_.data() + size_; }
    constexpr std::span<T> span() noexcept { return {items_.data(), size_}; }
    constexpr std::span<const T> span() const noexcept { return {items_.data(), size_}; }

private:
    std::array<T, Capacity> items_ {};
    std::size_t size_ = 0;
};
} // namespace base
