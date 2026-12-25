// Real-time touch-strip modulation events and lock-free bus for CLAP plugin instruments and FX slots.
//
// Safe under ForkJoin barriers: StripPlugModSpsc does not abort when consumer threads rotate across blocks
// (the ForkJoin barrier between stepModulation() and stepTracks() establishes happens-before).
#pragma once

#include "base/Limits.h"

#include <array>
#include <atomic>
#include <bit>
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

inline constexpr int kBusTrackInsertSlots = base::kTracks * base::kTrackChainMax; // 48
inline constexpr int kBusFxSlots =
    base::kTotalFxChainSlots + (base::kScenes - 1) * kBusTrackInsertSlots; // 103 + 15*48 = 823

// Maps (scene, logicalSlot in 0..kTotalFxChainSlots-1) to a unique, race-free StripPlugModBus slot:
//   - Rack buses (48..95), Send A/B (96..99), Master (100..102): already unique/global -> logicalSlot (48..102)
//   - Track inserts (0..47) on scene 0: logicalSlot (0..47)
//   - Track inserts (0..47) on scenes 1..15: 103 + (scene - 1) * 48 + logicalSlot (103..822)
inline constexpr int busFxSlotFor(int scene, int logicalSlot) noexcept
{
    if (scene < 0 || scene >= base::kScenes || logicalSlot < 0 || logicalSlot >= base::kTotalFxChainSlots)
        return -1;
    if (logicalSlot >= kBusTrackInsertSlots)
        return logicalSlot;
    return scene == 0 ? logicalSlot : (base::kTotalFxChainSlots + (scene - 1) * kBusTrackInsertSlots + logicalSlot);
}

struct StripPlugMod
{
    std::uint32_t clapId = 0;
    float value01 = 0.0f;
    float base01 = 0.0f;
    StripPlugKind kind = StripPlugKind::Value;
    StripPlugScope scope = StripPlugScope::TrackInstrument;
    std::uint8_t scene = 0;
    std::uint8_t track = 0;
    std::uint16_t fxSlot = 0; // 0..kBusFxSlots - 1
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
            s.store(0u, std::memory_order_relaxed);
    }

    bool pushFx(int slot, const StripPlugMod& ev) noexcept
    {
        if (slot < 0 || slot >= kBusFxSlots)
            return false;
        if (ev.scene < base::kScenes)
            fxTargetScenes_[static_cast<std::size_t>(slot)].fetch_or(static_cast<std::uint16_t>(1u << ev.scene),
                                                                     std::memory_order_release);
        return fxQueues_[static_cast<std::size_t>(slot)].push(ev);
    }

    bool popFx(int slot, StripPlugMod& out) noexcept
    {
        if (slot < 0 || slot >= kBusFxSlots)
            return false;
        return fxQueues_[static_cast<std::size_t>(slot)].pop(out);
    }

    std::uint16_t targetSceneMaskFx(int slot) const noexcept
    {
        if (slot < 0 || slot >= kBusFxSlots)
            return 0u;
        return fxTargetScenes_[static_cast<std::size_t>(slot)].load(std::memory_order_acquire);
    }

    void clearTargetSceneMaskFx(int slot, std::uint16_t clearMask) noexcept
    {
        if (slot < 0 || slot >= kBusFxSlots)
            return;
        fxTargetScenes_[static_cast<std::size_t>(slot)].fetch_and(static_cast<std::uint16_t>(~clearMask),
                                                                  std::memory_order_acq_rel);
    }

    std::uint8_t targetSceneFx(int slot) const noexcept
    {
        const std::uint16_t mask = targetSceneMaskFx(slot);
        return mask == 0u ? std::uint8_t{0xFFu} : static_cast<std::uint8_t>(std::countr_zero(mask));
    }

    // Consumer side only (the thread that pops): true when the slot's queue holds strip-mod events.
    bool hasFx(int slot) const noexcept
    {
        if (slot < 0 || slot >= kBusFxSlots)
            return false;
        return fxQueues_[static_cast<std::size_t>(slot)].hasItems();
    }

private:
    static constexpr std::size_t kFxQueueCapacity = 16;
    std::array<StripPlugModSpsc<kFxQueueCapacity>, kBusFxSlots> fxQueues_{};
    std::array<std::atomic<std::uint16_t>, kBusFxSlots> fxTargetScenes_{};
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
