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

const SampleRef* Project::sample(std::string_view id) const noexcept
{
    for (const auto& s : samples)
        if (s.id == id)
            return &s;
    return nullptr;
}

std::unique_ptr<Project> newProject()
{
    auto p = std::make_unique<Project>();
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& scene = p->scenes[static_cast<std::size_t>(s)];
        scene.colour = s % kPaletteColours;
        for (int t = 0; t < base::kTracks; ++t)
            scene.tracks[static_cast<std::size_t>(t)].colour = t % kPaletteColours;
    }
    return p;
}
} // namespace model
