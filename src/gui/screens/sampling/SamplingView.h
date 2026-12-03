// What SAMPLING/EDIT and LIVE SAMPLING know of the sampler (v1 ui/screens/sampling/SamplingHost.h, which the screens
// called directly): view "sampling", kept current by the app's sampling session. Null = no sampler (the screens show
// their empty state; REC still sends its command).
//   hub        the capture hub (ring + status; base/rt/CaptureHub.h): the INPUT meter, the growing take, the ring
//              view. Null until the first REC / arm allocated the ring.
//   unsaved    bit t = track t (0-based) of the current scene plays an unsaved take (RECORDED TEMP., SMP-010): the
//              leave question (UID-784)
//   liveTrack  the live take's track (0-based), −1 = none; liveUnsaved = it is not saved yet (UNSAVED TAKE, UID-789)
//   bpm / ppq / playing   the transport (the ring view's bar lines; stopped = frozen)
//   settings   the session values the screens' columns show (sampling.* / live.*: no catalogue row, v1 session
//              state), indexed by SamplingSetting; the screens write them with `sampling.set` (sampling/Commands.md)
#pragma once

#include "base/rt/CaptureHub.h"

#include <array>
#include <cstdint>

namespace gui::screens
{
enum SamplingSetting : int
{
    kSmpSource,       // sampling.source     0 LINE IN, 1 L, 2 R, 3 RESAMPLE, 4 … USB (v1 core/audio/InputChannels.h)
    kSmpThreshold,    // sampling.threshold  0 OFF, 1 … 41 = −60 … −20 dB, 42 PLAY
    kSmpLength,       // sampling.length     0 OFF, 1 … 4 BAR
    kSmpQuantize,     // sampling.quantize   0 OFF, 1 / 2 / 4 / 8 / 16 BEATS
    kLiveTrack,       // live.track          0–15
    kLiveLength,      // live.length         1/4, 1/2, 1, 2, 4, 8 BAR
    kLiveLoopAfterRec, // live.loopAfterRec  0 / 1
    kLiveNudge,       // live.nudge          frames
    kLiveSaveTo,      // live.saveTo         0 LIBRARY
    kSamplingSettings
};
// v1's defaults (core/params/catalogue/sampling.cpp, samplingui.cpp).
inline constexpr std::array<float, kSamplingSettings> kSamplingDefaults = {{0, 0, 0, 0, 0, 2, 0, 0, 0}};

struct SamplingView
{
    const base::capture::CaptureHub* hub = nullptr;
    std::uint32_t unsaved = 0; // bit t = track t of the current scene
    int liveTrack = -1;
    bool liveUnsaved = false;
    bool liveRetro = false;
    bool liveOverdub = false;
    int liveUndoCount = 0;
    int takeCount = 0;
    int activeTake = -1;
    bool canAutoProcess = false;
    std::int64_t activeDurationFrames = 0;
    std::int64_t activeStartFrame = 0;
    std::int64_t activeEndFrame = 0;
    double bpm = 120, ppq = 0;
    bool playing = false;
    std::array<float, kSamplingSettings> settings = kSamplingDefaults;
};
} // namespace gui::screens
