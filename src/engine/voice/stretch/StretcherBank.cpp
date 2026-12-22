#include "engine/voice/stretch/StretcherBank.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace engine::voice::stretch
{
struct StretcherBank::Set
{
    std::string name;  // rt-ok: built on the message thread, only read (installedName) on the audio thread
    bool none = false; // "none": MASTER TEMPO plays as RESAMPLE, no lane is used
    std::array<std::unique_ptr<TimeStretcher>, kLanes> lanes;
    // Each lane's input scratch, both channels (written through a const Set). Per lane, not shared: the fork-join
    // renders two partitions of the voices at once.
    std::array<std::unique_ptr<float[]>, 2 * kLanes> scratch;
    int scratchFrames = 0;
};

StretcherBank::StretcherBank() = default;

StretcherBank::~StretcherBank() = default; // the swap frees the installed, offered and retired sets

std::unique_ptr<StretcherBank::Set> StretcherBank::build(std::string_view backend) const
{
    const auto create = dsp::stretch::findBackend(backend);
    if (create == nullptr)
        return nullptr;
    auto set = std::make_unique<Set>(); // rt-ok: build(), message thread
    set->name = std::string(backend);   // rt-ok: build(), message thread
    set->none = backend == "none";
    int need = 4 * maxBlock_;
    for (int t = 0; t < kLanes; ++t)
    {
        auto s = create();
        if (! s)
            return nullptr;
        s->prepare(sampleRate_, maxBlock_, 2);
        const bool tiers = s->hasQualityTiers();
        if (tiers)
            s->setComputeAhead(t * maxBlock_); // stagger the grains of voices started together
        // The largest pull of one call over the ratio range and both tiers (the first call after a reset).
        if (t == 0 || tiers)
            for (int tier = 0; tier < 2; ++tier)
            {
                s->setQuality(tier);
                for (const double r : {0.25, 0.5, 1.0, 2.0, 4.0})
                    for (const double p : {0.5, 1.0, 2.0})
                    {
                        s->setRatios(r, p);
                        s->reset();
                        need = std::max(need, s->framesNeeded(maxBlock_));
                    }
            }
        s->setQuality(0);
        s->setRatios(1.0, 1.0);
        s->reset();
        set->lanes[static_cast<std::size_t>(t)] = std::move(s);
    }
    set->scratchFrames = need + maxBlock_;
    for (auto& v : set->scratch)
    {
        v = std::make_unique<float[]>(static_cast<std::size_t>(set->scratchFrames)); // rt-ok: build(), message thread
        std::fill_n(v.get(), set->scratchFrames, 0.0f);
    }
    return set;
}

void StretcherBank::take() noexcept
{
    const Set* s = swap_.update(block_);
    if (s != current_)
    {
        current_ = s;
        ++generation_;
        installs_.fetch_add(1, std::memory_order_relaxed);
    }
}

void StretcherBank::prepare(double sampleRate, int maxBlock)
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    maxBlock_ = std::max(1, maxBlock);
    prepared_ = true;
    laneLeaseMask_ = 0;
    externalHold_ = false;
    auto set = build(selected_);
    if (! set)
    {
        selected_ = std::string(kDefaultBackend); // rt-ok: prepare(), message thread
        set = build(selected_);
    }
    swap_.offer(std::move(set));
    take(); // device stopped: install at once
    swap_.collect(UINT64_MAX);
}

bool StretcherBank::select(std::string_view backend, const Log& log)
{
    if (dsp::stretch::findBackend(backend) == nullptr)
    {
        if (log)
            log("STRETCH backend=" + std::string(backend) + " unknown, keeping " + selected_); // rt-ok: message thread
        return false;
    }
    collect();
    if (prepared_)
    {
        auto set = build(backend);
        if (! set)
            return false;
        swap_.offer(std::move(set)); // replaces a set offered earlier and never taken
    }
    selected_ = std::string(backend); // rt-ok: select(), message thread
    if (log)
    {
        char line[160];
        std::snprintf(line, sizeof line, "STRETCH backend=%s lanes=%d rate=%.0f prime/block=%d (%s)", selected_.c_str(),
                      kLanes, sampleRate_, kMaxPrimesPerBlock,
                      backend == "none" ? "MASTER TEMPO plays as RESAMPLE" : "MASTER TEMPO time-stretch");
        log(line);
    }
    return true;
}

void StretcherBank::collect()
{
    swap_.collect(blockSeen_.load(std::memory_order_acquire));
}

void StretcherBank::setSampleTempo(int scene, int track, float bpm) noexcept
{
    const float safeBpm = (std::isfinite(bpm) && bpm > 0.0f) ? bpm : 0.0f;
    tempo_[tempoIndex(scene, track)].store(safeBpm, std::memory_order_relaxed);
    tempoVersion_.fetch_add(1, std::memory_order_relaxed);
}

void StretcherBank::beginBlock(const GovernorInput& fx) noexcept
{
    ++block_;
    take();
    blockSeen_.store(block_, std::memory_order_release);
    GovernorInput in = fx;
    in.masterTempoVoices = players_.exchange(0, std::memory_order_relaxed);
    decision_ = govern(in, config_);
    primes_ = kMaxPrimesPerBlock;
    if (current_ != nullptr)
        for (const auto& s : current_->lanes)
            s->setQuality(decision_.tier); // grain backends: from each lane's next note
    holdFlag_.store(holdNew(), std::memory_order_relaxed);
    tierFlag_.store(decision_.tier, std::memory_order_relaxed);
}

TimeStretcher* StretcherBank::lane(int track) noexcept
{
    if (current_ == nullptr || current_->none)
        return nullptr;
    return current_->lanes[static_cast<std::size_t>(laneIndex(track))].get();
}

int StretcherBank::acquireLane() noexcept
{
    if (current_ == nullptr || current_->none || holdNew() || laneLeaseMask_ == ~std::uint32_t{0})
        return -1;
    for (int i = 0; i < kLanes; ++i)
    {
        const std::uint32_t bit = std::uint32_t{1} << static_cast<unsigned>(i);
        if ((laneLeaseMask_ & bit) == 0u)
        {
            laneLeaseMask_ |= bit;
            return i;
        }
    }
    return -1;
}

void StretcherBank::releaseLane(int lane) noexcept
{
    if (lane < 0 || lane >= kLanes)
        return;
    laneLeaseMask_ &= ~(std::uint32_t{1} << static_cast<unsigned>(lane));
}

float* StretcherBank::scratch(int lane, int c) noexcept
{
    return current_ != nullptr ? current_->scratch[static_cast<std::size_t>(2 * laneIndex(lane) + (c & 1))].get()
                               : nullptr;
}

int StretcherBank::grantPrimes(int wanted) noexcept
{
    const int n = wanted < primes_ ? (wanted > 0 ? wanted : 0) : primes_;
    primes_ -= n;
    return n;
}

int StretcherBank::scratchFrames() const noexcept
{
    return current_ != nullptr ? current_->scratchFrames : 0;
}

std::string_view StretcherBank::installedName() const noexcept
{
    return current_ != nullptr ? std::string_view(current_->name) : std::string_view();
}
} // namespace engine::voice::stretch
