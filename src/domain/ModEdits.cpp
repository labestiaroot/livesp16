#include "domain/ModEdits.h"

#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace domain
{
namespace
{
const model::Lfo& lfoOf(const model::Project& p, int scene, int track) noexcept
{
    return p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
        .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))]
        .lfo;
}

int clampDepth(int depth) noexcept
{
    return std::clamp(depth, -100, 100);
}

int legacyDepthOf(int clampedDepth) noexcept
{
    return std::clamp(std::abs(clampedDepth), 0, 127);
}
} // namespace

bool setLfoTarget(edit::CommandBus& bus, int scene, int track, int slot, const std::string& destination, int depth,
                  int fxUnit, std::uint32_t clapParamId)
{
    const int sc = scene & (base::kScenes - 1);
    const int tr = track & (base::kTracks - 1);
    const int sl = std::clamp(slot, 0, model::kLfoTargets - 1);
    const int dp = clampDepth(depth);
    const int unit = std::clamp(fxUnit, 0, base::kTrackChainMax - 1);

    const auto& cur = lfoOf(bus.project(), sc, tr);
    model::Lfo next = cur;
    auto& target = next.targets[static_cast<std::size_t>(sl)];
    target.destination = destination;
    target.depth = static_cast<std::int8_t>(dp);
    target.fxUnit = static_cast<std::uint8_t>(unit);
    target.clapParamId = clapParamId;
    if (sl == 0)
    {
        next.destination = (destination.empty() || params::find(destination) != nullptr) ? destination : std::string{};
        next.depth = legacyDepthOf(dp);
    }
    if (next == cur)
        return false;
    return bus.execute(edit::makeSetValue("LFO TARGET", lfoValue(sc, tr), std::move(next), edit::Coalesce::Yes));
}

bool setLfoTargetDepth(edit::CommandBus& bus, int scene, int track, int slot, int depth)
{
    const int sc = scene & (base::kScenes - 1);
    const int tr = track & (base::kTracks - 1);
    const int sl = std::clamp(slot, 0, model::kLfoTargets - 1);
    const int dp = clampDepth(depth);

    const auto& cur = lfoOf(bus.project(), sc, tr);
    model::Lfo next = cur;
    next.targets[static_cast<std::size_t>(sl)].depth = static_cast<std::int8_t>(dp);
    if (sl == 0)
        next.depth = legacyDepthOf(dp);
    if (next == cur)
        return false;
    return bus.execute(edit::makeSetValue("LFO DEPTH", lfoValue(sc, tr), std::move(next), edit::Coalesce::Yes));
}

bool clearLfoTarget(edit::CommandBus& bus, int scene, int track, int slot)
{
    const int sc = scene & (base::kScenes - 1);
    const int tr = track & (base::kTracks - 1);
    const int sl = std::clamp(slot, 0, model::kLfoTargets - 1);

    const auto& cur = lfoOf(bus.project(), sc, tr);
    model::Lfo next = cur;
    next.targets[static_cast<std::size_t>(sl)] = model::LfoTarget{};
    if (sl == 0)
        next.destination.clear();
    if (next == cur)
        return false;
    return bus.execute(edit::makeSetValue("CLEAR LFO TARGET", lfoValue(sc, tr), std::move(next), edit::Coalesce::No));
}

bool setXyFxTargetRack(edit::CommandBus& bus, int targetRack)
{
    const int clamped = std::clamp(targetRack, -1, base::kRacks - 1);
    const auto& cur = bus.project().xyFx;
    model::XyFxState next = cur;
    next.targetRack = static_cast<std::int8_t>(clamped);
    if (next == cur)
        return false;
    return bus.execute(edit::makeSetValue("XY FX TARGET RACK", xyFxValue(), std::move(next), edit::Coalesce::No));
}
} // namespace domain
