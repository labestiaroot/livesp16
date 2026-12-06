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

const model::AfsSettings& afsOf(const model::Project& p, int /*scene*/) noexcept
{
    return p.settings.afs;
}

std::unique_ptr<edit::Command> setAfs(const model::Project& p, int /*scene*/, const model::AfsSettings& value)
{
    auto cmd = std::make_unique<edit::SetProjectAfs>(value);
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
