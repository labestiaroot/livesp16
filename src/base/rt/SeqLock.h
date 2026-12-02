// A small value written by one thread and read by any number of threads without locks: readers retry while a write
// is in progress. For values that must be read as a consistent whole, e.g. the MIDI time anchor {frame, ns,
// nsPerFrame, leadNs} (plan §9.1). The writer never waits; readers spin only across a concurrent write.
//
// The value is stored as relaxed atomic words, so the protocol is free of data races in the C++ memory model.
#pragma once

#include "base/Compiler.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace base::rt
{
template <typename T>
class SeqLock
{
    static_assert(std::is_trivially_copyable_v<T>, "SeqLock holds plain data");
    using Word = std::uintptr_t;
    static constexpr std::size_t kWords = (sizeof(T) + sizeof(Word) - 1) / sizeof(Word);

public:
    SeqLock() noexcept { store(T {}); }
    explicit SeqLock(const T& initial) noexcept { store(initial); }

    // Writer thread only.
    void store(const T& value) noexcept
    {
        std::array<Word, kWords> words {};
        std::memcpy(words.data(), &value, sizeof(T));
        const auto s = sequence_.load(std::memory_order_relaxed);
        sequence_.store(s + 1, std::memory_order_relaxed); // odd: write in progress
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < kWords; ++i)
            words_[i].store(words[i], std::memory_order_relaxed);
        sequence_.store(s + 2, std::memory_order_release);
    }

    // Any thread.
    T load() const noexcept
    {
        std::array<Word, kWords> words {};
        for (;;)
        {
            const auto before = sequence_.load(std::memory_order_acquire);
            if ((before & 1u) != 0)
                continue;
            for (std::size_t i = 0; i < kWords; ++i)
                words[i] = words_[i].load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence_.load(std::memory_order_relaxed) == before)
                break;
        }
        T value;
        std::memcpy(static_cast<void*>(&value), words.data(), sizeof(T)); // trivially copyable (asserted)
        return value;
    }

private:
    alignas(kCacheLine) std::atomic<std::uint32_t> sequence_ {0};
    alignas(kCacheLine) std::array<std::atomic<Word>, kWords> words_ {};
};
} // namespace base::rt
