#include "domain/FrameOps.h"

#include "edit/ChangeSet.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"

#include <algorithm>
#include <optional>

namespace domain::frame
{
namespace
{
std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }

// Writes the AFS settings of a scene (when it has its own) or of the project. The scene images carry the analog filter
// slot's settings: the scene's image is rebuilt (an Effect change of the scene), for the project's settings every
// scene's (a scene with its own keeps them; rebuilding it changes nothing); the Name change of the project dirties
// the project chunk.
class SetAfs final : public edit::Command
{
public:
    SetAfs(int scene, model::AfsSettings value) : Command(edit::CommandKind::Other), scene_(scene), value_(std::move(value)) {}
    std::string_view label() const override { return "ANALOG FILTER"; }
    void apply(model::Project& p) override
    {
        if (scene_ >= 0 && p.scenes[at(scene_)].afs)
            *p.scenes[at(scene_)].afs = value_;
        else
            p.settings.afs = value_;
    }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetAfs>(scene_, afsOf(before, scene_));
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        if (scene_ < 0)
            c.add(edit::StructuralChange {edit::Structure::Name, base::Scope::project(), {}});
        for (int s = 0; s < base::kScenes; ++s)
            if (scene_ < 0 || s == scene_)
                c.add(edit::StructuralChange {edit::Structure::Effect, base::Scope::ofScene(base::SceneIndex {s}), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_;
    model::AfsSettings value_;
};
} // namespace

std::string_view effectName(model::EffectType t) noexcept
{
    const auto id = engine::fxbank::effectIdOf(t);
    if (id.empty())
        return "NONE";
    const auto* d = fx::EffectRegistry::builtin().find(id);
    return d != nullptr && ! d->name.empty() ? d->name : id;
}

const model::AfsSettings& afsOf(const model::Project& p, int scene) noexcept
{
    if (scene >= 0 && scene < base::kScenes && p.scenes[at(scene)].afs)
        return *p.scenes[at(scene)].afs;
    return p.settings.afs;
}

std::unique_ptr<edit::Command> setAfs(const model::Project& p, int scene, const model::AfsSettings& value)
{
    const int s = scene >= 0 && scene < base::kScenes && p.scenes[at(scene)].afs ? scene : -1;
    if (afsOf(p, s) == value)
        return nullptr;
    return std::make_unique<SetAfs>(s, value);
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
