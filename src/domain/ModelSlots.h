// Addresses of the model values the domain's edits replace (edit::SetValue / edit::Exchange accessors): each names
// its target with the structural change it is (scene / track scope, pattern), so the engine forwarder rebuilds the
// right image. Scenes, tracks and patterns 0-based. Header-only.
#pragma once

#include "edit/Commands.h"
#include "model/Project.h"

namespace domain
{
namespace slots
{
inline model::Scene& sceneOf(model::Project& p, const edit::StructuralChange& w) noexcept
{
    return p.scenes[static_cast<std::size_t>(w.scope.scene.value() & (base::kScenes - 1))];
}
inline model::Track& trackOf(model::Project& p, const edit::StructuralChange& w) noexcept
{
    return sceneOf(p, w).tracks[static_cast<std::size_t>(w.scope.track.value() & (base::kTracks - 1))];
}
inline edit::StructuralChange trackChange(edit::Structure kind, int scene, int track) noexcept
{
    return {kind,
            base::Scope::ofTrack(base::SceneIndex {scene & (base::kScenes - 1)},
                                 base::TrackIndex {track & (base::kTracks - 1)}),
            {}};
}
inline edit::StructuralChange sceneChange(edit::Structure kind, int scene) noexcept
{
    return {kind, base::Scope::ofScene(base::SceneIndex {scene & (base::kScenes - 1)}), {}};
}
} // namespace slots

inline edit::ExchangeSlot<model::Pattern> patternValue(int scene, int pattern) noexcept
{
    return edit::patternSlot(base::SceneIndex {scene & (base::kScenes - 1)},
                             base::PatternIndex {pattern & (base::kPatterns - 1)});
}

// One effect slot: FX1 / FX2 of a track, or the scene's SEND / MASTER (FxSlot order 0–3).
inline edit::ExchangeSlot<model::EffectSlot> effectValue(int slot, int scene, int track) noexcept
{
    using W = edit::StructuralChange;
    using P = model::Project;
    switch (slot & 3)
    {
    case 0:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[0]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case 1:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[1]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case 2:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::sceneOf(p, w).sendFx; },
                slots::sceneChange(edit::Structure::Effect, scene)};
    default:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::sceneOf(p, w).masterFx; },
                slots::sceneChange(edit::Structure::Effect, scene)};
    }
}

inline edit::ExchangeSlot<model::Lfo> lfoValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Lfo& {
                return slots::trackOf(p, w).lfo;
            },
            slots::trackChange(edit::Structure::LfoTarget, scene, track)};
}

inline edit::ExchangeSlot<model::SliceSettings> sliceValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::SliceSettings& {
                return slots::trackOf(p, w).slices;
            },
            slots::trackChange(edit::Structure::Track, scene, track)};
}

// A track's playback block (the sample it plays and the region): a Sample change reloads the slot.
inline edit::ExchangeSlot<model::Playback> playbackValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Playback& {
                return slots::trackOf(p, w).playback;
            },
            slots::trackChange(edit::Structure::Sample, scene, track)};
}

inline edit::ExchangeSlot<std::vector<model::SampleRef>> samplePoolValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> std::vector<model::SampleRef>& {
                return p.samples;
            },
            {edit::Structure::Sample, base::Scope::project(), {}}};
}

inline edit::ExchangeSlot<model::MidiPortSettings> midiOutValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::MidiPortSettings& {
                return p.midi.output;
            },
            {edit::Structure::MidiSettings, base::Scope::project(), {}}};
}

inline edit::ExchangeSlot<model::Track> trackValue(int scene, int track) noexcept
{
    return edit::trackSlot(base::SceneIndex {scene & (base::kScenes - 1)}, base::TrackIndex {track & (base::kTracks - 1)});
}
} // namespace domain
