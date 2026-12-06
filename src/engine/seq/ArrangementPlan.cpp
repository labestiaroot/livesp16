#include "engine/seq/ArrangementPlan.h"

#include "model/Project.h"

#include <algorithm>

namespace engine::seq
{
void buildArrangementPlan(const model::Project& project, ArrangementPlan& out) noexcept
{
    const auto& sections = project.arrangement.sections;
    const int count = static_cast<int>(std::min<std::size_t>(sections.size(), kMaxRows));
    out.count = static_cast<std::uint16_t>(count);
    std::int64_t at = 0;
    for (int i = 0; i < count; ++i)
    {
        const auto& s = sections[static_cast<std::size_t>(i)];
        auto& r = out.rows[static_cast<std::size_t>(i)];
        const int clampedScene = std::clamp(s.scene, 0, base::kRacks - 1);
        r.scene = static_cast<std::uint8_t>(clampedScene);
        r.pattern = static_cast<std::uint8_t>(s.pattern & (base::kPatterns - 1));
        r.repeats = static_cast<std::uint8_t>(std::clamp(s.repeats, 1, kMaxRepeats));
        r.bpm = s.bpm.has_value() && *s.bpm > 0.0 ? static_cast<float>(*s.bpm) : 0.0f;
        r.rackMask = s.rackMask != 0 ? s.rackMask : static_cast<std::uint16_t>(1u << clampedScene);
        const int length = std::clamp(project.scenes[r.scene].patterns[r.pattern].length, 1, base::kStepsPerPattern);
        out.startPpq16[static_cast<std::size_t>(i)] = at;
        at += static_cast<std::int64_t>(r.repeats) * length;
    }
    out.startPpq16[static_cast<std::size_t>(count)] = at;
}
} // namespace engine::seq
