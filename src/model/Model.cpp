#include "model/Reflect.h"

#include <algorithm>

namespace model
{
// Every struct of fields.def: positive unique tags, every member listed.
#define APP_MODEL_STRUCT(S)                                                                                            \
    static_assert(detail::tagsValid<S>(), "fields.def: " #S " has a tag <= 0 or a tag used twice");                    \
    static_assert(reflectionComplete<S>(),                                                                             \
                  "fields.def: " #S " has a member that is not in the table (or one too many)");
#define APP_FIELD(S, m, tag, param)
#define APP_MODEL_END(S)
#include "model/fields.def"
#undef APP_MODEL_STRUCT
#undef APP_FIELD
#undef APP_MODEL_END

const StepModifier* PatternStepExtras::findOverride(int step, int track) const noexcept
{
    if (step < 0 || step >= base::kStepsPerPattern || track < 0 || track >= base::kTracks)
        return nullptr;
    const StepModifier key{static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), 100,
                           StepCondition::Always};
    const auto it = std::lower_bound(overrides.begin(), overrides.end(), key, StepModifier::before);
    if (it == overrides.end() || StepModifier::before(key, *it))
        return nullptr;
    return &*it;
}

std::uint8_t PatternStepExtras::effectiveProb(int step, int track) const noexcept
{
    if (track < 0 || track >= base::kTracks)
        return 100;
    if (const auto* ov = findOverride(step, track))
        return ov->prob > 100 ? static_cast<std::uint8_t>(100) : ov->prob;
    const std::uint8_t tp = trackProb[static_cast<std::size_t>(track)];
    return tp > 100 ? static_cast<std::uint8_t>(100) : tp;
}

StepCondition PatternStepExtras::effectiveCond(int step, int track) const noexcept
{
    if (track < 0 || track >= base::kTracks)
        return StepCondition::Always;
    if (const auto* ov = findOverride(step, track))
        return static_cast<int>(ov->cond) < kStepConditionCount ? ov->cond : StepCondition::Always;
    const StepCondition tc = trackCond[static_cast<std::size_t>(track)];
    return static_cast<int>(tc) < kStepConditionCount ? tc : StepCondition::Always;
}

void PatternStepExtras::setOverride(int step, int track, std::uint8_t prob, StepCondition cond)
{
    if (step < 0 || step >= base::kStepsPerPattern || track < 0 || track >= base::kTracks)
        return;
    const std::uint8_t clampedProb = prob > 100 ? static_cast<std::uint8_t>(100) : prob;
    const StepCondition validCond = static_cast<int>(cond) < kStepConditionCount ? cond : StepCondition::Always;
    const auto t = static_cast<std::size_t>(track);
    const StepModifier entry{static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), clampedProb, validCond};
    const auto it = std::lower_bound(overrides.begin(), overrides.end(), entry, StepModifier::before);
    const bool exists = it != overrides.end() && ! StepModifier::before(entry, *it);
    if (clampedProb == trackProb[t] && validCond == trackCond[t])
    {
        if (exists)
            overrides.erase(it);
        return;
    }
    if (exists)
        *it = entry;
    else
        overrides.insert(it, entry);
}

void PatternStepExtras::pruneDefaultOverrides()
{
    std::erase_if(overrides,
                  [this](const StepModifier& ov) noexcept
                  {
                      if (ov.step >= base::kStepsPerPattern || ov.track >= base::kTracks)
                          return true;
                      const auto t = static_cast<std::size_t>(ov.track);
                      return ov.prob == trackProb[t] && ov.cond == trackCond[t];
                  });
}

const StepLock* Pattern::lock(int step, int track, LockSlot slot) const noexcept
{
    const StepLock key{static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, 0.0, {}};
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
    const StepLock key{static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, 0.0, {}};
    const auto it = std::lower_bound(locks.begin(), locks.end(), key, StepLock::before);
    if (it == locks.end() || StepLock::before(key, *it))
        return false;
    locks.erase(it);
    return true;
}

namespace
{
int clampIndex(int value, int count) noexcept
{
    return std::clamp(value, 0, count - 1);
}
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
    case PatternScope::Global:
        break;
    case PatternScope::Scene:
        p = static_cast<int>(scenes[s].scenePattern);
        break;
    case PatternScope::Track:
        p = static_cast<int>(scenes[s].trackPatterns[t]);
        break;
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
            scene.tracks[static_cast<std::size_t>(t)].colour = t % kPaletteColours;
    }
    return p;
}
} // namespace model
