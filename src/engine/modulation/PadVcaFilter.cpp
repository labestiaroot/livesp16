#include "engine/modulation/PadVcaFilter.h"

#include <algorithm>
#include <cmath>

namespace engine::modulation
{
void PadVcaFilter::prepare(double sampleRate) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    reset();
}

void PadVcaFilter::reset() noexcept
{
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        targetPressure_[ti].store(0.0f, std::memory_order_relaxed);
        hold_[ti].store(false, std::memory_order_relaxed);
        smoothed_[ti] = 0.0f;
        latched_[ti] = 0.0f;
        filters_[ti].zero();
    }
}

float PadVcaFilter::normaliseAdcPressure(int rawAdc) noexcept
{
    constexpr float kFloor = 172.0f;
    constexpr float kCeiling = 874.0f;
    const float v = (static_cast<float>(rawAdc) - kFloor) / (kCeiling - kFloor);
    return std::clamp(v, 0.0f, 1.0f);
}

void PadVcaFilter::setPressure(int track, float pressure01) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    const float p = std::isfinite(pressure01) ? std::clamp(pressure01, 0.0f, 1.0f) : 0.0f;
    targetPressure_[static_cast<std::size_t>(track)].store(p, std::memory_order_relaxed);
}

void PadVcaFilter::setHold(int track, bool hold) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    hold_[static_cast<std::size_t>(track)].store(hold, std::memory_order_relaxed);
}

void PadVcaFilter::setConfig(int track, const PadModConfig& cfg) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    PadModConfig c = cfg;
    c.minCutoffHz = std::clamp(std::isfinite(cfg.minCutoffHz) ? cfg.minCutoffHz : 80.0f, 20.0f, 20000.0f);
    c.maxCutoffHz = std::clamp(std::isfinite(cfg.maxCutoffHz) ? cfg.maxCutoffHz : 18000.0f, c.minCutoffHz, 20000.0f);
    c.resonanceQ = std::clamp(std::isfinite(cfg.resonanceQ) ? cfg.resonanceQ : 1.2f, 0.5f, 12.0f);
    c.slewMs = std::clamp(std::isfinite(cfg.slewMs) ? cfg.slewMs : 10.0f, 5.0f, 15.0f);
    configs_[static_cast<std::size_t>(track)] = c;
}

void PadVcaFilter::processTrack(int track, float* l, float* r, int frames) noexcept
{
    if (track < 0 || track >= kTracks || l == nullptr || r == nullptr)
        return;
    const auto ti = static_cast<std::size_t>(track);
    const auto& cfg = configs_[ti];
    if (cfg.mode == PadModMode::Off)
        return;

    const int n = std::clamp(frames, 0, kBlockFrames);
    if (n <= 0)
        return;

    const float liveP = targetPressure_[ti].load(std::memory_order_relaxed);
    const bool held = hold_[ti].load(std::memory_order_relaxed);
    if (held)
    {
        if (liveP > latched_[ti])
            latched_[ti] = liveP;
    }
    else
    {
        latched_[ti] = liveP;
    }
    const float target = held ? latched_[ti] : liveP;

    const float coeff = static_cast<float>(1.0 - std::exp(-1.0 / (static_cast<double>(cfg.slewMs) * 0.001 * fs_)));
    const bool applyVca =
        cfg.mode == PadModMode::Vca || cfg.mode == PadModMode::VcaAndLpf || cfg.mode == PadModMode::VcaAndHpf;
    const bool applyLpf = cfg.mode == PadModMode::FilterLpf || cfg.mode == PadModMode::VcaAndLpf;
    const bool applyHpf = cfg.mode == PadModMode::FilterHpf || cfg.mode == PadModMode::VcaAndHpf;

    float cur = smoothed_[ti];
    for (int i = 0; i < n; ++i)
    {
        cur += (target - cur) * coeff;
        if (applyVca)
        {
            l[i] *= cur;
            r[i] *= cur;
        }
    }
    smoothed_[ti] = cur;

    if (applyLpf || applyHpf)
    {
        const double ratio = static_cast<double>(cfg.maxCutoffHz) / static_cast<double>(cfg.minCutoffHz);
        const double fc = static_cast<double>(cfg.minCutoffHz) * std::pow(ratio, static_cast<double>(cur));
        filters_[ti].setParams(fs_, fc, static_cast<double>(cfg.resonanceQ));
        filters_[ti].process(applyLpf ? fx::dsp::Svf::Mode::LowPass : fx::dsp::Svf::Mode::HighPass, l, r, n);
    }
}
} // namespace engine::modulation
