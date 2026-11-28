// Groovebox clip, Split 8+8, Scatter performance, and Live Looper model types. Pure C++20, no JUCE.
#pragma once

#include "core/model/Extras.h"
#include "core/model/Sample.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace core::model
{
enum class ClipSoundSource : std::uint8_t
{
    Track = 0,
    Clip = 1
};

constexpr std::string_view clipSoundSourceName(ClipSoundSource s) noexcept
{
    return s == ClipSoundSource::Clip ? std::string_view{"Clip"} : std::string_view{"Track"};
}

constexpr std::optional<ClipSoundSource> clipSoundSourceFromName(std::string_view s) noexcept
{
    if (s == "Track")
        return ClipSoundSource::Track;
    if (s == "Clip")
        return ClipSoundSource::Clip;
    return std::nullopt;
}

struct ClipSlot
{
    ClipSoundSource soundSource = ClipSoundSource::Track;
    SampleKey sample{};
    double start = 0.0;       // source frames
    double length = 0.0;      // source frames (0 = full)
    double crossfadeMs = 5.0; // 2..10 ms clean crossfade
    bool loop = true;
    bool active = false;
    std::string name{};
    Extras extras{};
    friend bool operator==(const ClipSlot&, const ClipSlot&) = default;
};

struct Split8x8Zone
{
    int trackIndex = 0; // 0..15
    int rootNote = 60;  // 0..119
    int scaleType = 0;  // ScaleType index
    bool polyphonic = false;
    friend bool operator==(const Split8x8Zone&, const Split8x8Zone&) = default;
};

struct Split8x8Config
{
    bool enabled = false;
    int splitPad = 8; // 8 = 8 lower pads (0..7) + 8 upper pads (8..15)
    Split8x8Zone lower{0, 36, 0, false};
    Split8x8Zone upper{1, 60, 0, true};
    Extras extras{};
    friend bool operator==(const Split8x8Config&, const Split8x8Config&) = default;
};

enum class ScatterKind : std::uint8_t
{
    Off = 0,
    Stutter = 1,
    Reverse = 2,
    HalfSpeed = 3,
    Gate = 4,
    PitchUp = 5,
    PitchDown = 6,
    Roll = 7
};

constexpr std::string_view scatterKindName(ScatterKind k) noexcept
{
    switch (k)
    {
    case ScatterKind::Off:
        return "Off";
    case ScatterKind::Stutter:
        return "Stutter";
    case ScatterKind::Reverse:
        return "Reverse";
    case ScatterKind::HalfSpeed:
        return "HalfSpeed";
    case ScatterKind::Gate:
        return "Gate";
    case ScatterKind::PitchUp:
        return "PitchUp";
    case ScatterKind::PitchDown:
        return "PitchDown";
    case ScatterKind::Roll:
        return "Roll";
    }
    return "Off";
}

constexpr std::optional<ScatterKind> scatterKindFromName(std::string_view s) noexcept
{
    if (s == "Off")
        return ScatterKind::Off;
    if (s == "Stutter")
        return ScatterKind::Stutter;
    if (s == "Reverse")
        return ScatterKind::Reverse;
    if (s == "HalfSpeed")
        return ScatterKind::HalfSpeed;
    if (s == "Gate")
        return ScatterKind::Gate;
    if (s == "PitchUp")
        return ScatterKind::PitchUp;
    if (s == "PitchDown")
        return ScatterKind::PitchDown;
    if (s == "Roll")
        return ScatterKind::Roll;
    return std::nullopt;
}

struct ScatterPreset
{
    bool enabled = false;
    ScatterKind kind = ScatterKind::Stutter;
    int divisionSteps = 2; // 1..16 (1/16th grain)
    int depth = 100;       // 0..100 %
    int feedback = 0;      // 0..100 %
    int barLength = 2;     // 1..2 bars (phase-locked <= 1.75 MiB ring buffer budget)
    Extras extras{};
    friend bool operator==(const ScatterPreset&, const ScatterPreset&) = default;
};

enum class LooperQuantize : std::uint8_t
{
    Off = 0,
    Beat = 1,
    Bar = 2,
    TwoBars = 3,
    FourBars = 4
};

constexpr std::string_view looperQuantizeName(LooperQuantize q) noexcept
{
    switch (q)
    {
    case LooperQuantize::Off:
        return "Off";
    case LooperQuantize::Beat:
        return "Beat";
    case LooperQuantize::Bar:
        return "Bar";
    case LooperQuantize::TwoBars:
        return "TwoBars";
    case LooperQuantize::FourBars:
        return "FourBars";
    }
    return "Bar";
}

constexpr std::optional<LooperQuantize> looperQuantizeFromName(std::string_view s) noexcept
{
    if (s == "Off")
        return LooperQuantize::Off;
    if (s == "Beat")
        return LooperQuantize::Beat;
    if (s == "Bar")
        return LooperQuantize::Bar;
    if (s == "TwoBars")
        return LooperQuantize::TwoBars;
    if (s == "FourBars")
        return LooperQuantize::FourBars;
    return std::nullopt;
}

struct LooperSlotConfig
{
    bool enabled = false;
    LooperQuantize qrec = LooperQuantize::Bar;
    int lengthBars = 2; // 1..16 bars
    int feedback = 100; // 0..100 %
    bool overdub = false;
    bool syncToTransport = true;
    double inputGainDb = 0.0; // -60..+24 dB
    Extras extras{};
    friend bool operator==(const LooperSlotConfig&, const LooperSlotConfig&) = default;
};
} // namespace core::model
