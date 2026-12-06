// Strong types for indices, scopes and units (plan §2 rule 4): a TrackIndex is not a SceneIndex, a Frames count is
// not a sample value, and nobody packs (scene << 4) | track by hand.
#pragma once

#include "base/Limits.h"

#include <compare>
#include <cstdint>

namespace base
{
// A bounded index 0 ≤ value < N with its own type per Tag.
template <typename Tag, int N>
class Index
{
public:
    static constexpr int kCount = N;

    constexpr Index() noexcept = default;
    constexpr explicit Index(int value) noexcept : value_(static_cast<std::int8_t>(value)) {}

    // False for the default-constructed "none" value and for anything out of range.
    constexpr bool valid() const noexcept { return value_ >= 0 && value_ < N; }
    constexpr int value() const noexcept { return value_; }
    // 1-based number as the instrument shows it ("TRACK 3").
    constexpr int number() const noexcept { return value_ + 1; }

    static constexpr Index none() noexcept { return Index {}; }
    static constexpr Index fromNumber(int oneBased) noexcept { return Index {oneBased - 1}; }

    constexpr auto operator<=> (const Index&) const noexcept = default;

private:
    static_assert(N > 0 && N <= 127);
    std::int8_t value_ = -1;
};

struct SceneTag;
struct TrackTag;
struct PatternTag;
struct KnobTag;
struct PadTag;
struct MidiChannelTag;
using SceneIndex = Index<SceneTag, kScenes>;
using RackIndex = SceneIndex;
using TrackIndex = Index<TrackTag, kTracks>;
using PatternIndex = Index<PatternTag, kPatterns>;
using KnobIndex = Index<KnobTag, kKnobs>;
using PadIndex = Index<PadTag, kPads>;
using MidiChannel = Index<MidiChannelTag, kMidiChannels>; // 0-based; number() is CH1..CH16

// Iterate every value of an index type: for (auto t : all<TrackIndex>()) …
template <typename I>
struct IndexRange
{
    struct It
    {
        int v;
        constexpr I operator* () const noexcept { return I {v}; }
        constexpr It& operator++ () noexcept { return ++v, *this; }
        constexpr bool operator!= (const It& o) const noexcept { return v != o.v; }
    };
    constexpr It begin() const noexcept { return {0}; }
    constexpr It end() const noexcept { return {I::kCount}; }
};
template <typename I>
constexpr IndexRange<I> all() noexcept
{
    return {};
}

// Where a parameter or an edit applies. Project-wide parameters have neither scene nor track; scene parameters
// (send/master FX, BPM) have a scene; track parameters have both.
struct Scope
{
    SceneIndex scene {};
    TrackIndex track {};

    static constexpr Scope project() noexcept { return {}; }
    static constexpr Scope ofScene(SceneIndex s) noexcept { return {s, {}}; }
    static constexpr Scope ofTrack(SceneIndex s, TrackIndex t) noexcept { return {s, t}; }

    constexpr bool isProject() const noexcept { return ! scene.valid() && ! track.valid(); }
    constexpr bool isScene() const noexcept { return scene.valid() && ! track.valid(); }
    constexpr bool isTrack() const noexcept { return scene.valid() && track.valid(); }

    // Dense key 0..(1 + kScenes + kScenes·kTracks − 1) for tables indexed by scope.
    constexpr int key() const noexcept
    {
        if (isTrack())
            return 1 + kScenes + scene.value() * kTracks + track.value();
        if (isScene())
            return 1 + scene.value();
        return 0;
    }
    static constexpr int kKeys = 1 + kScenes + kScenes * kTracks;

    constexpr auto operator<=> (const Scope&) const noexcept = default;
};

// A count of sample frames at the engine rate (44.1 kHz).
struct Frames
{
    std::int64_t value = 0;
    constexpr auto operator<=> (const Frames&) const noexcept = default;
    constexpr Frames operator+ (Frames o) const noexcept { return {value + o.value}; }
    constexpr Frames operator- (Frames o) const noexcept { return {value - o.value}; }
};

// Musical units.
struct Cents
{
    float value = 0.0f;
    constexpr auto operator<=> (const Cents&) const noexcept = default;
};
struct Semitones
{
    int value = 0;
    constexpr auto operator<=> (const Semitones&) const noexcept = default;
    constexpr Cents cents() const noexcept { return {static_cast<float>(value) * 100.0f}; }
};
// MIDI clock position in ticks at kPpqn plus a fraction (1/65536 tick).
struct Ppq
{
    std::int64_t ticks16 = 0; // ticks × 65536
    static constexpr Ppq ofTicks(std::int64_t t) noexcept { return {t * 65536}; }
    constexpr double quarters() const noexcept { return static_cast<double>(ticks16) / (65536.0 * kPpqn); }
    constexpr auto operator<=> (const Ppq&) const noexcept = default;
};
} // namespace base
