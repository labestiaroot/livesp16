#include "model/Reflect.h"

#include <algorithm>

namespace model
{
// Every struct of fields.def: positive unique tags, every member listed.
#define APP_MODEL_STRUCT(S)                                                                                            \
    static_assert(detail::tagsValid<S>(), "fields.def: " #S " has a tag <= 0 or a tag used twice");                   \
    static_assert(reflectionComplete<S>(), "fields.def: " #S " has a member that is not in the table (or one too many)");
#define APP_FIELD(S, m, tag, param)
#define APP_MODEL_END(S)
#include "model/fields.def"
#undef APP_MODEL_STRUCT
#undef APP_FIELD
#undef APP_MODEL_END

const StepLock* Pattern::lock(int step, int track, LockSlot slot) const noexcept
{
    const StepLock key {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, 0.0, {}};
    const auto it = std::lower_bound(locks.begin(), locks.end(), key, StepLock::before);
    if (it == locks.end() || StepLock::before(key, *it))
        return nullptr;
    return &*it;
}

void Pattern::setLock(StepLock l)
{
    const auto it = std::lower_bound(locks.begin(), locks.end(), l, StepLock::before);
    if (it != locks.end() && ! StepLock::before(l, *it))
        *it = l;
    else
        locks.insert(it, l);
}

bool Pattern::clearLock(int step, int track, LockSlot slot)
{
    const StepLock key {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, 0.0, {}};
    const auto it = std::lower_bound(locks.begin(), locks.end(), key, StepLock::before);
    if (it == locks.end() || StepLock::before(key, *it))
        return false;
    locks.erase(it);
    return true;
}

namespace
{
int clampIndex(int value, int count) noexcept { return std::clamp(value, 0, count - 1); }
} // namespace

const SampleRef* Project::sample(std::string_view id) const noexcept
{
    for (const auto& s : samples)
        if (s.id == id)
            return &s;
    return nullptr;
}

int Project::effectivePattern(int scene, int track) const noexcept
{
    const auto s = static_cast<std::size_t>(clampIndex(scene, base::kScenes));
    const auto t = static_cast<std::size_t>(clampIndex(track, base::kTracks));
    int p = settings.currentPattern;
    switch (settings.patternScope)
    {
        case PatternScope::Global: p = settings.currentPattern; break;
        case PatternScope::Scene: p = static_cast<int>(scenes[s].scenePattern); break;
        case PatternScope::Track: p = static_cast<int>(scenes[s].trackPatterns[t]); break;
    }
    return clampIndex(p, base::kPatterns);
}

std::unique_ptr<Project> newProject()
{
    auto p = std::make_unique<Project>();
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& scene = p->scenes[static_cast<std::size_t>(s)];
        scene.colour = s % kPaletteColours;
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& tr = scene.tracks[static_cast<std::size_t>(t)];
            tr.colour = t % kPaletteColours;
            tr.rackBus = static_cast<std::int8_t>(s);
        }
    }
    return p;
}
} // namespace model
