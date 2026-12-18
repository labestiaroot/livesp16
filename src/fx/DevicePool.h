// On-demand effect instance pool and lock-free RetireQueue (ADR-TWL-02).
//
// Message/worker thread: allocates and prepares EffectBase instances via acquire() / prewarm(), and reclaims
// retired instances via collect() after a grace period of >= 2 engine blocks.
// Audio thread: zero allocations/frees/locks; hot-swapped instances leave the audio thread via retire() into a
// bounded SPSC queue.
#pragma once

#include "base/rt/RetireQueue.h"
#include "base/rt/SpscQueue.h"
#include "fx/EffectBase.h"
#include "fx/FxProcessor.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace fx
{
enum class AllocationMode : std::uint8_t
{
    AllTypes,
    OnDemand
};

constexpr AllocationMode allocationModeOf(Instances mode) noexcept
{
    return mode == Instances::OnDemand ? AllocationMode::OnDemand : AllocationMode::AllTypes;
}

constexpr Instances instancesOf(AllocationMode mode) noexcept
{
    return mode == AllocationMode::OnDemand ? Instances::OnDemand : Instances::AllTypes;
}

class DevicePool
{
public:
    static constexpr std::size_t kRetireCapacity = 1024;
    static constexpr std::uint64_t kGraceBlocks = base::rt::RetireQueue<kRetireCapacity>::kGraceBlocks;
    static constexpr int kDefaultMaxPooledPerType = 16;

    DevicePool() = default;
    ~DevicePool();
    DevicePool(const DevicePool&) = delete;
    DevicePool& operator= (const DevicePool&) = delete;

    // Message thread: configures rate, block size, and allocation policy; releases any prior pooled/pending instances.
    void prepare(double sampleRate, int maxBlock, AllocationMode mode = AllocationMode::OnDemand,
                 int maxPooledPerType = kDefaultMaxPooledPerType);
    // Message thread: updates target format without clearing pooled entries (lazy re-prepare on acquire()).
    void setFormat(double sampleRate, int maxBlock) noexcept;
    void clear();

    // Message/worker thread: returns a prepared, reset instance for `desc` (reusing a recycled slab entry if any).
    std::unique_ptr<EffectBase> acquire(const EffectDescriptor* desc);
    // Message/worker thread: pre-warms up to `count` instances for `desc` in the pool. Returns count created.
    int prewarm(const EffectDescriptor* desc, int count = 1);

    // Audio thread: pushes a retired instance into the lock-free retire ring (zero allocations, wait-free).
    // Returns false if the retire ring is full (increments retireFullCount()).
    bool retire(EffectBase* instance, const EffectDescriptor* desc, std::uint64_t blockIndex,
                double preparedRate = 0.0, int preparedMaxBlock = 0) noexcept;
    bool canRetire() const noexcept { return retireQueue_.sizeApprox() < kRetireCapacity; }

    // Message/worker thread: drains retired instances and recycles/destroys those at least `graceBlocks` (>= 2) old.
    std::size_t collect(std::uint64_t currentBlock, std::uint64_t graceBlocks = kGraceBlocks);

    AllocationMode mode() const noexcept { return mode_; }
    double sampleRate() const noexcept { return sampleRate_; }
    int maxBlock() const noexcept { return maxBlock_; }
    std::size_t pooledCount() const noexcept { return pooled_.size(); }
    std::size_t pendingCount() const noexcept { return pending_.size(); }
    std::uint64_t createdCount() const noexcept { return created_; }
    std::uint64_t recycledCount() const noexcept { return recycled_; }
    std::uint64_t destroyedCount() const noexcept { return destroyed_; }
    std::uint64_t retireFullCount() const noexcept { return retireFull_.load(std::memory_order_relaxed); }
    std::uint64_t poolFullDrops() const noexcept { return poolFullDrops_; }
    std::uint64_t rePreparedCount() const noexcept { return rePrepared_; }
    std::uint64_t acquireHits() const noexcept { return acquireHits_; }
    std::uint64_t acquireMisses() const noexcept { return acquireMisses_; }
    // Any thread (relaxed): prepared-buffer bytes of the pool-resident instances (pooled slabs, pending retire
    // entries, the retire ring in flight). Instances handed out to the caller are the caller's books (the FX slot
    // bank counts them at adopt); exact for the buffer-heavy types (EffectBase::footprintBytes), 0 for
    // self-contained ones. Single-owner seams: retire() on the audio thread, everything else on the message thread.
    std::size_t residentBytes() const noexcept { return residentBytes_.load(std::memory_order_relaxed); }

private:
    struct PooledEntry
    {
        const EffectDescriptor* desc = nullptr;
        std::unique_ptr<EffectBase> instance;
        double sampleRate = 0.0;
        int maxBlock = 0;
    };

    struct RetiredEntry
    {
        EffectBase* instance = nullptr;
        const EffectDescriptor* desc = nullptr;
        std::uint64_t retiredAtBlock = 0;
        double preparedRate = 0.0;
        int preparedMaxBlock = 0;
    };

    int countPooled(const EffectDescriptor* desc) const noexcept;

    double sampleRate_ = base::kEngineRate;
    int maxBlock_ = base::kBlockFrames;
    AllocationMode mode_ = AllocationMode::OnDemand;
    int maxPooledPerType_ = kDefaultMaxPooledPerType;

    base::rt::SpscQueue<RetiredEntry, kRetireCapacity> retireQueue_;
    std::vector<RetiredEntry> pending_; // message thread only
    std::vector<PooledEntry> pooled_;   // message thread only
    std::uint64_t created_ = 0;
    std::uint64_t recycled_ = 0;
    std::uint64_t destroyed_ = 0;
    std::atomic<std::uint64_t> retireFull_ {0};
    std::uint64_t poolFullDrops_ = 0;
    std::uint64_t rePrepared_ = 0;
    std::uint64_t acquireHits_ = 0;
    std::uint64_t acquireMisses_ = 0;
    std::atomic<std::size_t> residentBytes_ {0};
};
} // namespace fx
