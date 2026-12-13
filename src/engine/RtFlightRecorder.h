// Lock-free real-time flight-recorder ring buffer (PR-E1C-4 T4.2): fixed-size power-of-2 ring of trivially_copyable
// RT telemetry events (Xrun, DspHighEnter, DspHighExit, SoftVoiceCapDrop, CrossTrackSteal).
//
// Threads:
//   - Audio thread (single producer): record() is wait-free, noexcept, 0 allocations, 100% lock-free on 32-bit armel
//     and 64-bit hosts (all atomics are 32-bit std::atomic<std::uint32_t>).
//   - Message thread (consumer): snapshot() (non-destructive) and drain() (advances read cursor) are TSan-clean via
//     per-slot 32-bit atomic seqlock with acquire/release ordering.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

namespace engine
{
enum class RtFlightEventKind : std::uint8_t
{
    None = 0,
    Xrun = 1,
    DspHighEnter = 2,
    DspHighExit = 3,
    SoftVoiceCapDrop = 4,
    CrossTrackSteal = 5,
};

struct RtFlightEvent
{
    std::uint64_t blockIndex = 0;
    std::uint32_t cycles = 0;
    std::uint16_t activeVoices = 0;
    std::uint16_t softCap = 0;
    std::uint16_t detail = 0; // steal count, previous softCap, or over-budget metadata
    std::int8_t rack = -1;
    std::int8_t track = -1;
    RtFlightEventKind kind = RtFlightEventKind::None;
    std::array<std::uint8_t, 3> reserved {};
};

static_assert(std::is_trivially_copyable_v<RtFlightEvent>, "RtFlightEvent must be trivially copyable");
static_assert(sizeof(RtFlightEvent) == 24, "RtFlightEvent must stay compact (6 x uint32_t)");

class RtFlightRecorder
{
public:
    static constexpr std::size_t kCapacity = 256;
    static constexpr std::size_t kMask = kCapacity - 1;
    static_assert((kCapacity & kMask) == 0, "RtFlightRecorder capacity must be a power of 2");
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "32-bit atomics must be lock-free");

    RtFlightRecorder() noexcept = default;
    RtFlightRecorder(const RtFlightRecorder&) = delete;
    RtFlightRecorder& operator= (const RtFlightRecorder&) = delete;

    // Message thread (engine stopped / prepare): resets ring state and cursors.
    void reset() noexcept
    {
        writeSeq_.store(0u, std::memory_order_relaxed);
        readSeq_.store(0u, std::memory_order_relaxed);
        for (auto& slot : slots_)
            slot.reset();
    }

    // Audio thread (wait-free, noexcept, 0 allocs): records one RT event, overwriting oldest slot on wrap.
    void record(const RtFlightEvent& ev) noexcept
    {
        const std::uint32_t pos = writeSeq_.load(std::memory_order_relaxed);
        slots_[static_cast<std::size_t>(pos & kMask)].store(ev);
        writeSeq_.store(pos + 1u, std::memory_order_release);
    }

    void record(RtFlightEventKind kind, std::uint64_t blockIndex, std::uint32_t cycles, std::uint16_t activeVoices,
                std::uint16_t softCap, std::int8_t rack = -1, std::int8_t track = -1,
                std::uint16_t detail = 0) noexcept
    {
        RtFlightEvent ev {};
        ev.blockIndex = blockIndex;
        ev.cycles = cycles;
        ev.activeVoices = activeVoices;
        ev.softCap = softCap;
        ev.detail = detail;
        ev.rack = rack;
        ev.track = track;
        ev.kind = kind;
        record(ev);
    }

    // Message thread (non-destructive, TSan-clean): copies up to out.size() newest events in chronological order.
    std::size_t snapshot(std::span<RtFlightEvent> out) const noexcept
    {
        if (out.empty())
            return 0u;
        const std::uint32_t w = writeSeq_.load(std::memory_order_acquire);
        const std::uint32_t avail = w < static_cast<std::uint32_t>(kCapacity)
                                        ? w
                                        : static_cast<std::uint32_t>(kCapacity);
        const std::uint32_t count = static_cast<std::uint32_t>(std::min<std::size_t>(avail, out.size()));
        const std::uint32_t start = w - count;
        for (std::uint32_t i = 0; i < count; ++i)
            out[i] = slots_[static_cast<std::size_t>((start + i) & kMask)].load();
        return count;
    }

    // Message thread (single consumer, TSan-clean): drains unread events in chronological order, advancing read cursor.
    std::size_t drain(std::span<RtFlightEvent> out) noexcept
    {
        if (out.empty())
            return 0u;
        const std::uint32_t w = writeSeq_.load(std::memory_order_acquire);
        std::uint32_t r = readSeq_.load(std::memory_order_relaxed);
        const std::uint32_t unread = w - r;
        if (unread > static_cast<std::uint32_t>(kCapacity))
            r = w - static_cast<std::uint32_t>(kCapacity);
        const std::uint32_t avail = w - r;
        const std::uint32_t count = static_cast<std::uint32_t>(std::min<std::size_t>(avail, out.size()));
        for (std::uint32_t i = 0; i < count; ++i)
            out[i] = slots_[static_cast<std::size_t>((r + i) & kMask)].load();
        readSeq_.store(r + count, std::memory_order_release);
        return count;
    }

    std::uint32_t totalRecorded() const noexcept { return writeSeq_.load(std::memory_order_acquire); }
    static constexpr std::size_t capacity() noexcept { return kCapacity; }

private:
    struct Slot
    {
        static constexpr std::size_t kWords = (sizeof(RtFlightEvent) + sizeof(std::uint32_t) - 1u) / sizeof(std::uint32_t);
        std::atomic<std::uint32_t> seq {0};
        std::array<std::atomic<std::uint32_t>, kWords> words {};

        void reset() noexcept
        {
            seq.store(0u, std::memory_order_relaxed);
            for (auto& w : words)
                w.store(0u, std::memory_order_relaxed);
        }

        void store(const RtFlightEvent& ev) noexcept
        {
            std::array<std::uint32_t, kWords> raw {};
            std::memcpy(raw.data(), &ev, sizeof(RtFlightEvent));
            const std::uint32_t s = seq.load(std::memory_order_relaxed);
            seq.store(s + 1u, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
            for (std::size_t i = 0; i < kWords; ++i)
                words[i].store(raw[i], std::memory_order_relaxed);
            seq.store(s + 2u, std::memory_order_release);
        }

        RtFlightEvent load() const noexcept
        {
            std::array<std::uint32_t, kWords> raw {};
            for (;;)
            {
                const std::uint32_t s1 = seq.load(std::memory_order_acquire);
                if ((s1 & 1u) != 0u)
                    continue;
                for (std::size_t i = 0; i < kWords; ++i)
                    raw[i] = words[i].load(std::memory_order_relaxed);
                std::atomic_thread_fence(std::memory_order_acquire);
                if (seq.load(std::memory_order_relaxed) == s1)
                    break;
            }
            RtFlightEvent ev {};
            std::memcpy(static_cast<void*>(&ev), raw.data(), sizeof(RtFlightEvent));
            return ev;
        }
    };

    std::atomic<std::uint32_t> writeSeq_ {0};
    std::atomic<std::uint32_t> readSeq_ {0};
    std::array<Slot, kCapacity> slots_ {};
};
} // namespace engine
