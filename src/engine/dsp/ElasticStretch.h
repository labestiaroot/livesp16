// Clean-room phase-coherent / zplane-style hybrid time-stretch backend for WarpedStem (zero RT allocs, rt-lint = 0).
//
// Features:
//   - Built on GrainStretcher (Q32.32 exact framesNeeded, zero-latency centre-mapped OLA, 2 quality tiers).
//   - Transient-aware phase reset: spectral flux + HF energy ratio detects drum/percussive attacks and locks
//     analysis phases cleanly (prevents pre-echo & transient smearing).
//   - Vertical & horizontal phase coherence: parabolic spectral peak frequency estimation + Laroche-Dolson
//     region phase locking + inter-channel phase-preserving mid-side stereo rotation.
#pragma once

#include "engine/voice/stretch/GrainStretcher.h"
#include "engine/voice/stretch/StretchFft.h"

#include <memory>
#include <vector>

namespace engine::dsp
{
class ElasticStretch final : public engine::voice::stretch::GrainStretcher
{
public:
    static std::unique_ptr<engine::voice::TimeStretcher> make();

    // Telemetry for tests/diagnostics (RT-safe read).
    std::uint64_t transientResets() const noexcept { return transientResets_; }

protected:
    Geometry geometryFor(int tier, double sampleRate) const noexcept override;
    void allocateCore(int channels) override;
    void resetCore() noexcept override;
    void synthesise(std::int64_t anaStart, int anaHop) noexcept override;

private:
    engine::voice::stretch::StretchFft fft_;
    int n_ = 1024;
    int bins_ = 513;
    int transientCooldown_ = 0;
    float prevFluxEnergy_ = 0.0f;
    float prevHfEnergy_ = 0.0f;
    std::uint64_t transientResets_ = 0;

    std::vector<float> anaWin_, synWin_, identWin_;
    std::vector<float> re_, im_, frame_[2];
    std::vector<float> xr_[2], xi_[2];
    std::vector<float> mr_, mi_, mag_, prevMag_, phase_;
    std::vector<float> prevPhase_, prevTheta_, theta_, rotC_, rotS_;
    std::vector<int> peaks_;
};
} // namespace engine::dsp
