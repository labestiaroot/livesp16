// The engine's 32 pooled time-stretchers of the selected backend, the swap that changes the backend,
// the per-block governor and the priming budget (audio.stretchBackend, ADR-TWL-05 §4.1).
//
//   message thread   prepare(rate, block)   builds the selected backend's set (device stopped: installed at once)
//                    select(name, log)      builds a new set (allocates) and offers it through base::rt::ObjectSwap;
//                                           the audio thread takes it at its next block start (plan §5.4: one swap
//                                           mechanism for every immutable object); logs "STRETCH backend=…"
//                    collect()              frees the sets the audio thread retired (after their grace period)
//                    setSampleTempo(…)      the sample BPM of [scene][track] (sidecar bpm / bars, PLY-031); any thread
//   audio thread     beginBlock(fx)         takes an offered set, runs the governor on the FX load and on the number
//                                           of MASTER TEMPO voices of the previous block, refills the priming budget
//                    lane(t), acquireLane(), releaseLane(), tryPrime(), countPlayer(), holdNew(), scratch
//
// Backends: dsp::stretch::backends() — "wsola" (own time-domain), "pvoc" (own phase vocoder), "none" (resample only =
// MASTER TEMPO plays as RESAMPLE). The default, provisional until a device bench and a listening test decide:
// kDefaultBackend. Priming: at most kMaxPrimesPerBlock MASTER TEMPO note starts per block; further starts wait for the
// next block (≤ 1.45 ms late).
#pragma once

#include "base/Limits.h"
#include "base/rt/ObjectSwap.h"
#include "dsp/stretch/TimeStretcher.h"
#include "engine/voice/stretch/StretchGovernor.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace engine::voice::stretch
{
using dsp::stretch::TimeStretcher;

class StretcherBank
{
public:
    static constexpr int kLanes = 32;
    static_assert(kLanes > 0 && kLanes <= 32, "laneLeaseMask_ covers up to 32 lanes");
    static constexpr int kMaxPrimesPerBlock = 2;
    static constexpr std::string_view kDefaultBackend = "wsola"; // provisional
    using Log = std::function<void(const std::string&)>;         // rt-ok: message-thread logging hook

    StretcherBank();
    ~StretcherBank();
    StretcherBank(const StretcherBank&) = delete;
    StretcherBank& operator=(const StretcherBank&) = delete;

    // ---- message thread ----
    void prepare(double sampleRate, int maxBlock);              // device stopped
    bool select(std::string_view backend, const Log& log = {}); // false: unknown name (nothing changes)
    void collect();
    std::string selected() const { return selected_; }                        // rt-ok: message thread
    void setGovernorConfig(const GovernorConfig& c) noexcept { config_ = c; } // before the device starts
    // ---- any thread ----
    void setSampleTempo(int scene, int track, float bpm) noexcept;
    float sampleTempo(int scene, int track) const noexcept
    {
        return tempo_[tempoIndex(scene, track)].load(std::memory_order_relaxed);
    }
    bool holding() const noexcept { return holdFlag_.load(std::memory_order_relaxed); } // the caution chip
    int tierNow() const noexcept { return tierFlag_.load(std::memory_order_relaxed); }
    std::uint32_t installs() const noexcept { return installs_.load(std::memory_order_relaxed); }
    std::uint32_t tempoVersion() const noexcept { return tempoVersion_.load(std::memory_order_relaxed); }

    // ---- audio thread ----
    void beginBlock(const GovernorInput& fx) noexcept;
    TimeStretcher* lane(int track) noexcept; // null when the backend is "none" or nothing is prepared
    int acquireLane() noexcept;              // bounded 0..kLanes-1 lease, or -1 when exhausted / held
    void releaseLane(int lane) noexcept;
    std::uint32_t leasedLanesMask() const noexcept { return laneLeaseMask_; }
    std::uint32_t generation() const noexcept { return generation_; } // changes with every installed set
    // The priming budget: tryPrime() takes one start (single-threaded use); the engine instead hands the budget out in
    // track order before the parallel render (grantPrimes, VoiceStretch::setGrants), so which starts are primed does
    // not depend on thread timing (dsp_threads = 0 ≡ 1).
    bool tryPrime() noexcept { return primes_ > 0 ? (--primes_, true) : false; }
    int grantPrimes(int wanted) noexcept; // ≤ wanted starts from this block's budget
    void countPlayer() noexcept { players_.fetch_add(1, std::memory_order_relaxed); } // any render thread
    bool holdNew() const noexcept { return decision_.holdNew || externalHold_; }
    void setExternalHold(bool hold) noexcept
    {
        externalHold_ = hold;
        holdFlag_.store(holdNew(), std::memory_order_relaxed);
    }
    const GovernorDecision& decision() const noexcept { return decision_; }
    // Lane `lane`'s input scratch of channel c: scratchFrames() floats (one per lane, safe across render threads).
    float* scratch(int lane, int c) noexcept;
    int scratchFrames() const noexcept;
    std::string_view installedName() const noexcept;

    struct Set; // the backend's lanes and scratch (StretcherBank.cpp)

private:
    static std::size_t tempoIndex(int scene, int track) noexcept
    {
        return static_cast<std::size_t>((scene & (base::kScenes - 1)) * base::kTracks + (track & (base::kTracks - 1)));
    }
    static int laneIndex(int lane) noexcept
    {
        if (lane >= 0 && lane < kLanes)
            return lane;
        const int rem = lane % kLanes;
        return rem < 0 ? rem + kLanes : rem;
    }
    std::unique_ptr<Set> build(std::string_view backend) const;
    void take() noexcept; // audio thread (or prepare, device stopped): installs an offered set

    double sampleRate_ = base::kEngineRate;
    int maxBlock_ = base::kBlockFrames;
    bool prepared_ = false;
    std::string selected_{kDefaultBackend}; // rt-ok: message thread only
    GovernorConfig config_{};

    base::rt::ObjectSwap<Set> swap_;
    const Set* current_ = nullptr;            // audio thread: swap_.current()
    std::uint64_t block_ = 0;                 // audio thread: blocks begun (the retire clock)
    std::atomic<std::uint64_t> blockSeen_{0}; // audio → message: block_ for collect()
    std::atomic<std::uint32_t> installs_{0};
    std::uint32_t generation_ = 0;

    GovernorDecision decision_{};
    bool externalHold_ = false;
    std::atomic<int> players_{0};
    int primes_ = kMaxPrimesPerBlock;
    std::uint32_t laneLeaseMask_ = 0;
    std::atomic<bool> holdFlag_{false};
    std::atomic<int> tierFlag_{0};
    std::atomic<std::uint32_t> tempoVersion_{1};
    std::array<std::atomic<float>, base::kScenes * base::kTracks> tempo_{};
};
} // namespace engine::voice::stretch
