// Real-time touch-strip modulation events and lock-free bus for CLAP plugin instruments and FX slots.
//
// Safe under ForkJoin barriers: StripPlugModSpsc does not abort when consumer threads rotate across blocks
// (the ForkJoin barrier between stepModulation() and stepTracks() establishes happens-before).
#pragma once

#include "base/Limits.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace engine::mod
{
enum class StripPlugKind : std::uint8_t
{
    Value = 0,
    Mod   = 1,
    Cc    = 2
};

enum class StripPlugScope : std::uint8_t
{
    TrackInstrument = 0,
    FxSlot          = 1,
    MidiCc          = 2
};

inline constexpr std::uint8_t kStripModActive  = 1u << 0;
inline constexpr std::uint8_t kStripModRelease = 1u << 1;
inline constexpr std::uint8_t kStripModStepped = 1u << 2;

struct StripPlugMod
{
    std::uint32_t clapId = 0;
    float value01 = 0.0f;
    float base01 = 0.0f;
    StripPlugKind kind = StripPlugKind::Value;
    StripPlugScope scope = StripPlugScope::TrackInstrument;
    std::uint8_t scene = 0;
    std::uint8_t track = 0;
    std::uint16_t fxSlot = 0; // 0..438 (base::kSparseTotalFxChainSlots - 1)
    std::uint8_t channel = 0; // 0=track default, 1..16 explicit
    std::uint8_t flags = 0;
};
static_assert(std::is_trivially_copyable_v<StripPlugMod>);

// SPSC lock-free ring buffer without thread-id abort (safe under ForkJoin barriers).
template <std::size_t Capacity = 32>
class StripPlugModSpsc
{
    static_assert((Capacity & (Capacity - 1)) == 0 && Capacity >= 2, "capacity must be a power of two");

public:
    bool push(const StripPlugMod& ev) noexcept
    {
        const auto head = head_.load(std::memory_order_relaxed);
        if (head - tailCache_ == Capacity)
        {
            tailCache_ = tail_.load(std::memory_order_acquire);
            if (head - tailCache_ == Capacity)
                return false;
        }
        slots_[head & (Capacity - 1)] = ev;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    bool pop(StripPlugMod& out) noexcept
    {
        const auto tail = tail_.load(std::memory_order_relaxed);
        if (tail == headCache_)
        {
            headCache_ = head_.load(std::memory_order_acquire);
            if (tail == headCache_)
                return false;
        }
        out = slots_[tail & (Capacity - 1)];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    void clear() noexcept
    {
        const auto h = head_.load(std::memory_order_acquire);
        headCache_ = h;
        tail_.store(h, std::memory_order_release);
    }

    // Consumer side only (the thread that pops): true when the queue holds events. Wait-free.
    bool hasItems() const noexcept
    {
        return tail_.load(std::memory_order_relaxed) != head_.load(std::memory_order_acquire);
    }

private:
    static constexpr std::size_t kCacheLineBytes = 64;
    alignas(kCacheLineBytes) std::atomic<std::size_t> head_ {0};
    std::size_t tailCache_ = 0;
    alignas(kCacheLineBytes) std::atomic<std::size_t> tail_ {0};
    std::size_t headCache_ = 0;
    alignas(kCacheLineBytes) std::array<StripPlugMod, Capacity> slots_ {};
};

class StripPlugModBus
{
public:
    StripPlugModBus() noexcept
    {
        for (auto& s : fxTargetScenes_)
            s.store(0xFFu, std::memory_order_relaxed);
    }

    bool pushFx(int slot, const StripPlugMod& ev) noexcept
    {
        if (slot < 0 || slot >= base::kSparseTotalFxChainSlots)
            return false;
        fxTargetScenes_[static_cast<std::size_t>(slot)].store(ev.scene, std::memory_order_release);
        return fxQueues_[static_cast<std::size_t>(slot)].push(ev);
    }

    bool popFx(int slot, StripPlugMod& out) noexcept
    {
        if (slot < 0 || slot >= base::kSparseTotalFxChainSlots)
            return false;
        return fxQueues_[static_cast<std::size_t>(slot)].pop(out);
    }

    std::uint8_t targetSceneFx(int slot) const noexcept
    {
        if (slot < 0 || slot >= base::kSparseTotalFxChainSlots)
            return 0xFFu;
        return fxTargetScenes_[static_cast<std::size_t>(slot)].load(std::memory_order_acquire);
    }

    // Consumer side only (the thread that pops): true when the slot's queue holds strip-mod events.
    bool hasFx(int slot) const noexcept
    {
        if (slot < 0 || slot >= base::kSparseTotalFxChainSlots)
            return false;
        return fxQueues_[static_cast<std::size_t>(slot)].hasItems();
    }

private:
    static constexpr std::size_t kFxQueueCapacity = 16;
    std::array<StripPlugModSpsc<kFxQueueCapacity>, base::kSparseTotalFxChainSlots> fxQueues_ {};
    std::array<std::atomic<std::uint8_t>, base::kSparseTotalFxChainSlots> fxTargetScenes_ {};
};

class StripPlugModRegistry
{
public:
    static constexpr std::size_t kMaxBuses = 128;

    static bool registerBus(const void* key, StripPlugModBus* bus) noexcept
    {
        if (key == nullptr || bus == nullptr)
            return false;
        auto& t = table();
        while (t.lock.test_and_set(std::memory_order_acquire))
        {
        }
        bool ok = false;
        for (auto& e : t.entries)
        {
            if (e.key == key)
            {
                e.bus = bus;
                ok = true;
                break;
            }
        }
        if (! ok)
        {
            for (auto& e : t.entries)
            {
                if (e.key == nullptr)
                {
                    e.key = key;
                    e.bus = bus;
                    ok = true;
                    break;
                }
            }
        }
        t.lock.clear(std::memory_order_release);
        return ok;
    }

    static void unregisterBus(const void* key) noexcept
    {
        if (key == nullptr)
            return;
        auto& t = table();
        while (t.lock.test_and_set(std::memory_order_acquire))
        {
        }
        for (auto& e : t.entries)
        {
            if (e.key == key)
            {
                e.key = nullptr;
                e.bus = nullptr;
                break;
            }
        }
        t.lock.clear(std::memory_order_release);
    }

    static StripPlugModBus* findBus(const void* key) noexcept
    {
        if (key == nullptr)
            return nullptr;
        auto& t = table();
        while (t.lock.test_and_set(std::memory_order_acquire))
        {
        }
        StripPlugModBus* found = nullptr;
        for (const auto& e : t.entries)
        {
            if (e.key == key)
            {
                found = e.bus;
                break;
            }
        }
        t.lock.clear(std::memory_order_release);
        return found;
    }

private:
    struct Entry
    {
        const void* key;
        StripPlugModBus* bus;
    };
    struct Table
    {
        std::atomic_flag lock {};
        std::array<Entry, kMaxBuses> entries {};
    };
    static Table& table() noexcept
    {
        static Table t {};
        return t;
    }
};
} // namespace engine::mod
