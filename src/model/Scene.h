// One rack / scene: stereo RackBus strip, 16 tracks, 16 patterns (plan §4.1, ADR-TWL-05).
#pragma once

#include "base/Limits.h"
#include "model/Pattern.h"
#include "model/Track.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace model
{
struct RackBus
{
    std::string name{};
    int colour = -1;
    int volume = 100; // 0..127
    int pan = 0;      // -64..+64, matching Track::pan
    bool mute = false;
    bool solo = false;
    int sendA = 0;              // 0..127
    int sendB = 0;              // 0..127
    bool sendAPreFader = false; // Send A tap: false = Post-Fader (default), true = Pre-Fader
    bool sendBPreFader = false; // Send B tap: false = Post-Fader (default), true = Pre-Fader
    OutputAssign output = OutputAssign::Master;
    QuantizeUnit launchQuantize = QuantizeUnit::Pattern;
    std::array<EffectSlot, base::kRackChainMax> deviceChain{};
    LaunchMode launchMode = LaunchMode::Layered;
    Unknown unknown{};
    friend bool operator==(const RackBus&, const RackBus&) = default;

    static constexpr int chainSlotCount() noexcept { return base::kRackChainMax; }
    EffectSlot& chainSlot(int i) noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kRackChainMax ? base::kRackChainMax - 1 : i);
        return deviceChain[static_cast<std::size_t>(idx)];
    }
    const EffectSlot& chainSlot(int i) const noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kRackChainMax ? base::kRackChainMax - 1 : i);
        return deviceChain[static_cast<std::size_t>(idx)];
    }
};

struct SceneRouting // RoutingData (project-global in v5)
{
    AssignMode assignMode = AssignMode::MasterPlus6;
    int headphoneSource = 0; // HP CUE: 0 = master, else a pair/channel
    FxMode fxMode = FxMode::Both;
    Unknown unknown{};
    friend bool operator==(const SceneRouting&, const SceneRouting&) = default;
};
using ProjectRouting = SceneRouting;

struct AfsSettings // the analog filter send (stock DaveSmith*): project-global single-owner (RED-01 / CTRL-MR-08)
{
    bool enabled = false;
    AfsRouteMode routeMode = AfsRouteMode::Off;
    int sendMode = 0;
    int sendTrack = -1; // −1 = none
    AfsTargetKind targetKind = AfsTargetKind::Master;
    int targetRack = 0; // 0..kRacks-1
    Unknown unknown{};
    friend bool operator==(const AfsSettings&, const AfsSettings&) = default;
};

struct Scene
{
    std::string name{};
    int colour = -1;             // −1 = none
    std::optional<double> bpm{}; // deprecated legacy metadata (ignored by audio transport)
    std::array<Track, base::kTracks> tracks;
    std::array<Pattern, base::kPatterns> patterns;
    std::uint8_t scenePattern = 0;
    std::array<std::uint8_t, base::kTracks> trackPatterns{};
    RackBus bus{};
    Unknown unknown{};
    friend bool operator==(const Scene&, const Scene&) = default;
};
using Rack = Scene;
} // namespace model
