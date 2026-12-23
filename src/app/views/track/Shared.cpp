#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "app/PowerHost.h"
#include "app/SampleHost.h"
#include "app/UiSync.h"
#include "edit/CommandBus.h"
#include "gui/core/ScreenHost.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>

namespace app::track
{
const model::Project& Shared::project() const noexcept
{
    return ctx.bus->project();
}

bool Shared::screenBlank() const noexcept
{
    return ctx.power != nullptr && ctx.power->dimmed();
}

const dsp::SampleBuffer* Shared::buffer(int track) const noexcept
{
    if (ctx.samples == nullptr)
        return nullptr;
    return ctx.samples->tracks().current(base::SceneIndex(scene()), base::TrackIndex(track & (base::kTracks - 1)));
}

int Shared::scene() const noexcept
{
    if (const auto* st = ctx.state())
        return st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                     : ((st->scene - 1) & (base::kScenes - 1));
    return project().settings.currentScene & (base::kScenes - 1);
}

int Shared::pattern() const noexcept
{
    if (const auto* st = ctx.state())
        return (st->pattern - 1) & (base::kPatterns - 1);
    return project().settings.currentPattern & (base::kPatterns - 1);
}

int Shared::track() const noexcept
{
    if (const auto* st = ctx.state())
        return (st->selectedTrack - 1) & (base::kTracks - 1);
    return 0;
}

int Shared::playStep(int length, float* fraction) const noexcept
{
    if (fraction != nullptr)
        *fraction = 0;
    if (length <= 0)
        return 0;
    engine::UiFeed liveFeed{};
    const engine::UiFeed* feed = ctx.frameFeed;
    if (feed == nullptr)
    {
        if (ctx.engine == nullptr)
            return 0;
        liveFeed = ctx.engine->feed();
        feed = &liveFeed;
    }
    if (! feed->playing || feed->ppq < 0.0 || feed->scene != scene() || feed->pattern != pattern())
        return 0;
    // The step being heard, from the pattern's pass start (shared with UiSync and SurfaceHost::paintLamps for 0-frame
    // lag between SequenceScreen and hardware step LEDs).
    const double steps = app::heardPatternStep(feed->heardPpq, feed->patternStartPpq, feed->ppq);
    const double whole = std::floor(steps);
    if (fraction != nullptr)
        *fraction = static_cast<float>(steps - whole);
    const auto len = static_cast<long long>(length);
    return static_cast<int>(((static_cast<long long>(whole) % len) + len) % len) + 1;
}

void Shared::toast(std::string_view text) const
{
    if (ctx.host != nullptr)
        ctx.host->showToast(text);
}
} // namespace app::track
