// Per-pad VCA / LPF / HPF pre-insert modulation (ADR-024 §3.3.D: Pad VCA / Filter).
//
// Receives continuous pad pressure (0..1, normalised from 10-bit ADC RX[0x06..0x25] or virtual panel) lock-free via
// atomics, supports HOLD latching, applies 10 ms anti-zipper slew, and runs pre-insert per track in RT (0 allocs).
#pragma once

#include "engine/EngineApi.h"
#include "engine/fx/dsp/Filters.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::modulation
{
enum class PadModMode : std::uint8_t
{
    Off = 0,
    Vca,
    FilterLpf,
    FilterHpf,
    VcaAndLpf,
    VcaAndHpf
};

struct PadModConfig
{
    PadModMode mode = PadModMode::Off;
    float minCutoffHz = 80.0f;
    float maxCutoffHz = 18000.0f;
    float resonanceQ = 1.2f;
    float slewMs = 10.0f; // 5..15 ms anti-zipper smoothing
};

class PadVcaFilter
{
public:
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // Lock-free pressure update (any thread: panel reader / UI / audio).
    void setPressure(int track, float pressure01) noexcept;
    void setHold(int track, bool hold) noexcept;
    void setConfig(int track, const PadModConfig& cfg) noexcept;

    // Raw 10-bit SP-16 pad ADC helper (floor 172 -> ceiling 874 -> 0..1).
    static float normaliseAdcPressure(int rawAdc) noexcept;

    // Pre-insert per-track audio-thread processing (bit-transparent when Mode::Off).
    void processTrack(int track, float* l, float* r, int frames = kBlockFrames) noexcept;

    float currentLevel(int track) const noexcept { return smoothed_[static_cast<std::size_t>(track & 15)]; }
    PadModMode mode(int track) const noexcept { return configs_[static_cast<std::size_t>(track & 15)].mode; }

private:
    double fs_ = 44100.0;
    std::array<std::atomic<float>, kTracks> targetPressure_{};
    std::array<std::atomic<bool>, kTracks> hold_{};
    std::array<PadModConfig, kTracks> configs_{};
    std::array<float, kTracks> smoothed_{};
    std::array<float, kTracks> latched_{};
    std::array<fx::dsp::Svf, kTracks> filters_{};
};
} // namespace engine::modulation
