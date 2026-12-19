// The UI's one view of the engine's audio → UI feeds (v1 ui/shell/Feeds.h): per-track, master and send levels in dB
// with the UI-side decay (20 dB per motion.meter-release), peak hold (motion.peak-hold), a 2 s clip latch, trigger
// flashes detected from the meter rise (UID-503) and the per-track play positions (PLY-045). v2: the GUI does not see
// the engine (layering); the app supplies plain snapshots once per frame (supply()), the shell polls.
//
// Unsupplied (tests, previews), the widgets fall back to the shell's UiState (master meter, pad-press flashes).
// No allocation; message thread only.
#pragma once

#include "base/Limits.h"
#include "params/Ids.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace gui
{
struct UiState;

float toDb(float linear) noexcept; // linear peak → dBFS, −120 for silence

struct MeterSnapshot
{
    std::array<std::array<float, 2>, base::kTracks> trackPeak {}; // linear
    std::array<float, 2> masterPeak {}, sendPeak {}, sendBPeak {}, headphonePeak {};
    std::array<std::array<float, 2>, base::kRacks> rackPeak {}; // linear
    std::array<float, base::kRacks> rackGrDb {};
};
struct PlayheadSnapshot
{
    std::array<float, base::kTracks> trackPosition {}; // 0–1, negative = idle
    PlayheadSnapshot() { trackPosition.fill(-1.0f); }
};

class EngineFeeds
{
public:
    static constexpr double kClipLatchMs = 2000; // UI-216: the clip indicator latches 2 s (no token)
    static constexpr float kPeakHoldFloorDb = -96.0f;
    static constexpr float kPeakHoldCeilDb = 6.0f;
    static constexpr float kPeakHoldSilenceDb = -120.0f;
    static constexpr float kPeakHoldDecayDbPerSec = 18.0f; // smooth numeric Peak dB decay after hold window (D-07)

    EngineFeeds() noexcept
    {
        rackPeakHold_.fill(kPeakHoldSilenceDb);
        rackPeakHoldAtMs_.fill(-1e9);
        trackPeakHold_.fill(kPeakHoldSilenceDb);
        trackPeakHoldAtMs_.fill(-1e9);
        busPeakHold_.fill(kPeakHoldSilenceDb);
        busPeakHoldAtMs_.fill(-1e9);
    }

    // The app (or a test): this frame's snapshots, read by the next poll.
    void supply(const MeterSnapshot& m, const PlayheadSnapshot& p) noexcept
    {
        supplied_ = m;
        suppliedPlayhead_ = p;
        live_ = true;
    }
    void reset() noexcept { *this = EngineFeeds {}; }

    // Once per frame (a second call with the same nowMs does nothing). `state` may be null.
    // `silencedMask`: bit r = rack r is muted/silent (UiSync's mute/volume truth); its levels decay to silence.
    void poll(double nowMs, const UiState* state, std::uint16_t silencedMask = 0) noexcept;
    bool live() const noexcept { return live_; }

    struct Level
    {
        float db[2] = {-120.0f, -120.0f}, peakDb[2] = {-120.0f, -120.0f};
        double peakAtMs[2] = {-1e9, -1e9}, clipAtMs[2] = {-1e9, -1e9};
    };
    const Level& track(int track1Based) const noexcept
    {
        return tracks_[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    const Level& rack(int rack1Based) const noexcept
    {
        return racks_[static_cast<std::size_t>((rack1Based - 1) & (base::kRacks - 1))];
    }
    float rackGrDb(int rack1Based) const noexcept
    {
        return rackGrDb_[static_cast<std::size_t>((rack1Based - 1) & (base::kRacks - 1))];
    }
    // Smooth-decaying numeric Peak dB hold per Rack / Track / Bus (D-07, clamped to [-96.0, +6.0] dB or -120.0 = -INF).
    float rackPeakHoldDb(int rack1Based) const noexcept
    {
        return rackPeakHold_[static_cast<std::size_t>((rack1Based - 1) & (base::kRacks - 1))];
    }
    const std::array<float, base::kRacks>& rackPeakHold() const noexcept { return rackPeakHold_; }
    float trackPeakHoldDb(int track1Based) const noexcept
    {
        return trackPeakHold_[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    const std::array<float, base::kTracks>& trackPeakHold() const noexcept { return trackPeakHold_; }
    // Typed bus accessors (PR-R1, exhaustive switch in Feeds.cpp).
    const Level& bus(params::MeterBusId id) const noexcept;
    float busPeakHoldDb(params::MeterBusId id) const noexcept;
    float masterPeakHoldDb() const noexcept { return busPeakHoldDb(params::MeterBusId::Master); }
    float sendPeakHoldDb() const noexcept { return busPeakHoldDb(params::MeterBusId::Send); }
    float sendBPeakHoldDb() const noexcept { return busPeakHoldDb(params::MeterBusId::SendB); }
    float headphonePeakHoldDb() const noexcept { return busPeakHoldDb(params::MeterBusId::Headphone); }
    const Level& master() const noexcept { return bus(params::MeterBusId::Master); }
    const Level& send() const noexcept { return bus(params::MeterBusId::Send); }
    const Level& sendB() const noexcept { return bus(params::MeterBusId::SendB); }
    const Level& headphone() const noexcept { return bus(params::MeterBusId::Headphone); }
    double lastHitMs(int track1Based) const noexcept
    {
        return hitMs_[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    float position(int track1Based) const noexcept
    {
        return playhead_.trackPosition[static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1))];
    }
    std::uint64_t frames() const noexcept { return polls_; }

private:
    MeterSnapshot supplied_ {};
    PlayheadSnapshot suppliedPlayhead_ {}, playhead_ {};
    bool live_ = false;
    double lastPollMs_ = -1e18;
    std::uint64_t polls_ = 0;
    std::array<Level, base::kTracks> tracks_ {};
    std::array<Level, base::kRacks> racks_ {};
    std::array<float, base::kRacks> rackGrDb_ {};
    std::array<float, base::kRacks> rackPeakHold_ {};
    std::array<double, base::kRacks> rackPeakHoldAtMs_ {};
    std::array<float, base::kTracks> trackPeakHold_ {};
    std::array<double, base::kTracks> trackPeakHoldAtMs_ {};
    std::array<float, params::kMeterBusCount> busPeakHold_ {};
    std::array<double, params::kMeterBusCount> busPeakHoldAtMs_ {};
    std::array<double, base::kTracks> hitMs_ {};
    std::array<Level, params::kMeterBusCount> buses_ {};
};
} // namespace gui
