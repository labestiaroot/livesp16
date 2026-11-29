// One destination's modulation for a block (plan §5.4, FX-084 / LFO-003): the matrix sums the Offset contributions
// of the LFOs, the touch strip and the motion player and keeps the winning Override; the destination applies it on
// top of its stored or locked value where it reads the value, never by writing the stored value.
#pragma once

namespace engine::mod
{
struct ModValue
{
    float offset01 = 0.0f;   // Σ Offset contributions (fraction of the normalised range)
    float override01 = 0.0f; // the winning Override value (0–1), when hasOverride
    bool hasOverride = false;

    // clamp((override or base) + offset, 0, 1) on the normalised range.
    constexpr float apply(float base01) const noexcept
    {
        const float v = (hasOverride ? override01 : base01) + offset01;
        return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }
};
} // namespace engine::mod
