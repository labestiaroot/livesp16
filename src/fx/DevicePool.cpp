#include "fx/DevicePool.h"

#include <algorithm>

namespace fx
{
DevicePool::~DevicePool()
{
    clear();
}

void DevicePool::prepare(double sampleRate, int maxBlock, AllocationMode mode, int maxPooledPerType)
{
    clear();
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    maxBlock_ = maxBlock >= base::kBlockFrames ? maxBlock : base::kBlockFrames;
    mode_ = mode;
    maxPooledPerType_ = std::max(0, maxPooledPerType);
    created_ = 0;
    recycled_ = 0;
    destroyed_ = 0;
    retireFull_.store(0, std::memory_order_relaxed);
    poolFullDrops_ = 0;
    rePrepared_ = 0;
    acquireHits_ = 0;
    acquireMisses_ = 0;
}

void DevicePool::setFormat(double sampleRate, int maxBlock) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    maxBlock_ = maxBlock >= base::kBlockFrames ? maxBlock : base::kBlockFrames;
}

void DevicePool::clear()
{
    retireQueue_.releaseOwnership();
    RetiredEntry entry;
    while (retireQueue_.pop(entry))
    {
        delete entry.instance; // rt-ok: message thread clear/destruction
        ++destroyed_;
    }
    for (auto& p : pending_)
    {
        delete p.instance; // rt-ok: message thread clear/destruction
        ++destroyed_;
    }
    pending_.clear();
    pooled_.clear();
}

int DevicePool::countPooled(const EffectDescriptor* desc) const noexcept
{
    int n = 0;
    for (const auto& entry : pooled_)
        if (entry.desc == desc)
            ++n;
    return n;
}

std::unique_ptr<EffectBase> DevicePool::acquire(const EffectDescriptor* desc)
{
    if (desc == nullptr || desc->create == nullptr)
        return nullptr;
    for (std::size_t i = 0; i < pooled_.size(); ++i)
    {
        if (pooled_[i].desc == desc && pooled_[i].instance)
        {
            auto entry = std::move(pooled_[i]);
            pooled_[i] = std::move(pooled_.back());
            pooled_.pop_back();
            if (entry.sampleRate != sampleRate_ || entry.maxBlock != maxBlock_)
            {
                entry.instance->prepare(sampleRate_, maxBlock_);
                ++rePrepared_;
            }
            entry.instance->reset();
            ++acquireHits_;
            return std::move(entry.instance);
        }
    }
    auto inst = desc->create(); // rt-ok: message thread pool acquire
    if (! inst)
        return nullptr;
    inst->prepare(sampleRate_, maxBlock_);
    inst->reset();
    ++created_;
    ++acquireMisses_;
    return inst;
}

int DevicePool::prewarm(const EffectDescriptor* desc, int count)
{
    if (desc == nullptr || desc->create == nullptr || count <= 0 || maxPooledPerType_ <= 0)
        return 0;
    const int have = countPooled(desc);
    const int room = std::max(0, maxPooledPerType_ - have);
    const int target = std::min(count, room);
    int added = 0;
    for (int i = 0; i < target; ++i)
    {
        auto inst = desc->create(); // rt-ok: message thread pool prewarm
        if (! inst)
            break;
        inst->prepare(sampleRate_, maxBlock_);
        pooled_.push_back({desc, std::move(inst), sampleRate_, maxBlock_}); // rt-ok: message thread pool prewarm
        ++created_;
        ++added;
    }
    return added;
}

bool DevicePool::retire(EffectBase* instance, const EffectDescriptor* desc, std::uint64_t blockIndex,
                        double preparedRate, int preparedMaxBlock) noexcept
{
    if (instance == nullptr)
        return true;
    const bool pushed = retireQueue_.push(RetiredEntry {instance, desc, blockIndex, preparedRate, preparedMaxBlock});
    if (! pushed)
        retireFull_.fetch_add(1, std::memory_order_relaxed);
    return pushed;
}

std::size_t DevicePool::collect(std::uint64_t currentBlock, std::uint64_t graceBlocks)
{
    const std::uint64_t effectiveGrace = std::max<std::uint64_t>(graceBlocks, kGraceBlocks);
    RetiredEntry entry;
    while (retireQueue_.pop(entry))
        pending_.push_back(entry); // rt-ok: message thread collect

    std::size_t handled = 0;
    std::size_t kept = 0;
    for (auto& p : pending_)
    {
        if (currentBlock >= p.retiredAtBlock + effectiveGrace)
        {
            if (p.instance != nullptr)
            {
                if (mode_ == AllocationMode::OnDemand && p.desc != nullptr)
                {
                    if (countPooled(p.desc) < maxPooledPerType_)
                    {
                        const double rate = p.preparedRate > 0.0 ? p.preparedRate : sampleRate_;
                        const int blk = p.preparedMaxBlock >= base::kBlockFrames ? p.preparedMaxBlock : maxBlock_;
                        pooled_.push_back({p.desc, std::unique_ptr<EffectBase>(p.instance), rate, blk}); // rt-ok: message thread collect
                        ++recycled_;
                    }
                    else
                    {
                        delete p.instance; // rt-ok: message thread collect
                        ++destroyed_;
                        ++poolFullDrops_;
                    }
                }
                else
                {
                    delete p.instance; // rt-ok: message thread collect
                    ++destroyed_;
                }
            }
            ++handled;
        }
        else
        {
            pending_[kept++] = p;
        }
    }
    pending_.resize(kept); // rt-ok: message thread collect
    return handled;
}
} // namespace fx
