#include "domain/SampleEdits.h"

#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"

#include <algorithm>
#include <memory>

namespace domain
{
namespace
{
const model::Track& trackOf(const model::Project& p, int scene, int track) noexcept
{
    return p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
        .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
}
} // namespace

bool assignSample(edit::CommandBus& bus, int scene, int track, const SampleLoad& load)
{
    if (load.ref.id.empty())
        return false;
    const auto& p = bus.project();
    const auto& now = trackOf(p, scene, track);
    model::Playback next = now.playback;
    next.sample = load.ref.id;
    const std::int64_t frames = std::max<std::int64_t>(0, load.frames);
    if (load.keepRegion)
    {
        next.start = std::clamp<std::int64_t>(next.start, 0, frames);
        next.length = std::clamp<std::int64_t>(next.length > 0 ? next.length : frames, 0, frames - next.start);
        next.loopStart = std::clamp<std::int64_t>(next.loopStart, next.start, next.start + next.length);
    }
    else
    {
        next.start = 0;
        next.length = frames;
        next.loopStart = load.loopStart ? std::clamp<std::int64_t>(*load.loopStart, 0, next.length) : 0;
    }
    const bool known = p.sample(load.ref.id) != nullptr;
    const bool slicesDefault = now.slices == model::SliceSettings {};
    if (known && next == now.playback && (! load.resetSlices || slicesDefault))
        return false;
    auto group = std::make_unique<edit::CommandGroup>("LOAD SAMPLE");
    if (! known)
    {
        auto pool = p.samples;
        pool.push_back(load.ref);
        group->add(edit::makeSetValue("LOAD SAMPLE", samplePoolValue(), std::move(pool), edit::Coalesce::No));
    }
    if (load.resetSlices && ! slicesDefault)
        group->add(edit::makeSetValue("LOAD SAMPLE", sliceValue(scene, track), model::SliceSettings {}, edit::Coalesce::No));
    group->add(edit::makeSetValue("LOAD SAMPLE", playbackValue(scene, track), std::move(next), edit::Coalesce::No));
    bus.execute(std::move(group));
    return true;
}

bool unloadSample(edit::CommandBus& bus, int scene, int track)
{
    const auto& now = trackOf(bus.project(), scene, track).playback;
    if (now.sample.empty())
        return false;
    model::Playback next = now;
    next.sample.clear();
    bus.execute(edit::makeSetValue("UNLOAD SAMPLE", playbackValue(scene, track), std::move(next), edit::Coalesce::No));
    return true;
}

bool restoreSample(edit::CommandBus& bus, int scene, int track, const model::Playback& playback,
                   const model::SliceSettings& slices, std::string_view label)
{
    const auto& now = trackOf(bus.project(), scene, track);
    if (now.playback == playback && now.slices == slices)
        return false;
    auto group = std::make_unique<edit::CommandGroup>(std::string(label));
    if (now.slices != slices)
        group->add(edit::makeSetValue(label, sliceValue(scene, track), slices, edit::Coalesce::No));
    if (now.playback != playback)
        group->add(edit::makeSetValue(label, playbackValue(scene, track), playback, edit::Coalesce::No));
    bus.execute(std::move(group));
    return true;
}
} // namespace domain
