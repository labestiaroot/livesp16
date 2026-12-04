// One scene: 16 tracks, 16 patterns, Send and Master FX, routing, AFS (plan §4.1; stock SceneData).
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
    std::string name {};
    int colour = -1;
    int volume = 100; // 0..127
    int pan = 0;      // -64..+64, matching Track::pan
    bool mute = false;
    bool solo = false;
    int sendA = 0;    // 0..127
    int sendB = 0;    // 0..127
    OutputAssign output = OutputAssign::Master;
    QuantizeUnit launchQuantize = QuantizeUnit::Pattern;
    Unknown unknown {};
    friend bool operator== (const RackBus&, const RackBus&) = default;
};

struct SceneRouting // RoutingData
{
    AssignMode assignMode = AssignMode::MasterPlus6;
    int headphoneSource = 0; // HP CUE: 0 = master, else a pair/channel
    FxMode fxMode = FxMode::Both;
    Unknown unknown {};
    friend bool operator== (const SceneRouting&, const SceneRouting&) = default;
};

struct AfsSettings // the analog filter send (stock DaveSmith*): per project and per scene (A p.24)
{
    bool enabled = false;
    AfsRouteMode routeMode = AfsRouteMode::Off;
    int sendMode = 0;
    int sendTrack = -1; // −1 = none
    Unknown unknown {};
    friend bool operator== (const AfsSettings&, const AfsSettings&) = default;
};

struct Scene
{
    std::string name {};
    int colour = -1;              // −1 = none
    std::optional<double> bpm {}; // none = the project tempo
    std::array<Track, base::kTracks> tracks;
    std::array<Pattern, base::kPatterns> patterns;
    EffectSlot sendFx {};
    EffectSlot masterFx {};
    SceneRouting routing {};
    std::optional<AfsSettings> afs {}; // none = the project's
    std::array<RackBus, base::kRackBuses> rackBuses {};
    std::uint8_t scenePattern = 0;
    std::array<std::uint8_t, base::kTracks> trackPatterns {};
    Unknown unknown {};
    friend bool operator== (const Scene&, const Scene&) = default;
};
} // namespace model
