#include "domain/FrameOps.h"

#include "edit/Commands.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"

namespace domain::frame
{
std::string_view effectName(model::EffectType t) noexcept
{
    const auto id = engine::fxbank::effectIdOf(t);
    if (id.empty())
        return "NONE";
    const auto* d = fx::EffectRegistry::builtin().find(id);
    return d != nullptr && ! d->name.empty() ? d->name : id;
}

// PR-SSOT-RACK (W9): the project's single-owner store — the same settings engine::scene::afsConfigOf resolves into
// every SceneImage (RED-01 / CTRL-MR-08). The model has no per-scene AFS, so `scene` is intentionally unread.
const model::AfsSettings& afsOf(const model::Project& p, int /*scene*/) noexcept
{
    return p.settings.afs;
}

// Writes that single-owner store (one undo step); null when nothing changes.
std::unique_ptr<edit::Command> setAfs(const model::Project& p, int /*scene*/, const model::AfsSettings& value)
{
    model::AfsSettings normalized = value;
    normalized.targetRack = std::clamp(normalized.targetRack, 0, base::kRacks - 1);
    normalized.sendTrack = std::clamp(normalized.sendTrack, -1, base::kTracks - 1);
    if (normalized.targetKind == model::AfsTargetKind::Master)
    {
        normalized.targetRack = 0;
        normalized.sendTrack = -1;
    }
    else if (normalized.targetKind == model::AfsTargetKind::Rack)
    {
        normalized.sendTrack = -1;
    }
    auto cmd = std::make_unique<edit::SetProjectAfs>(normalized);
    if (cmd->value() == p.settings.afs)
        return nullptr;
    return cmd;
}

model::QuantizeUnit recordQuantizeUnit(int index) noexcept
{
    return index <= 0 ? model::QuantizeUnit::Off : model::QuantizeUnit::Step;
}

int recordQuantizeIndex(model::QuantizeUnit u, int remembered) noexcept
{
    switch (u)
    {
    case model::QuantizeUnit::Off:
        return 0;
    case model::QuantizeUnit::Step:
        return remembered >= 1 && remembered < kRecordQuantizeCount ? remembered : kRecordQuantizeDefault;
    case model::QuantizeUnit::Beat:
    case model::QuantizeUnit::Bar:
    case model::QuantizeUnit::Pattern:
        break;
    }
    return kRecordQuantizeCount - 1; // a coarser grid than the list has: its coarsest entry
}
} // namespace domain::frame
