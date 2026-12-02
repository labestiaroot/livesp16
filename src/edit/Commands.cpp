#include "edit/Commands.h"

#include <algorithm>

namespace edit
{
namespace
{
std::size_t index(int v) noexcept { return static_cast<std::size_t>(v); }

model::Pattern& patternAt(model::Project& p, const StepAt& at) noexcept
{
    return p.scenes[index(at.scene.value())].patterns[index(at.pattern.value())];
}

const model::Pattern& patternAt(const model::Project& p, const StepAt& at) noexcept
{
    return p.scenes[index(at.scene.value())].patterns[index(at.pattern.value())];
}

StructuralChange stepChange(Structure kind, const StepAt& at) noexcept
{
    return {kind, base::Scope::ofTrack(at.scene, at.track), at.pattern};
}
} // namespace

// ---- SetParam
std::unique_ptr<SetParam> SetParam::raw(params::ParamId id, base::Scope scope, double modelValue, Coalesce coalesce)
{
    auto cmd = std::make_unique<SetParam>(id, scope, modelValue, coalesce);
    cmd->raw_ = true;
    return cmd;
}

void SetParam::apply(model::Project& project)
{
    if (raw_)
        params::setRaw(project, id_, scope_, value_);
    else
        params::set(project, id_, scope_, value_);
}

std::unique_ptr<Command> SetParam::inverse(const model::Project& before) const
{
    const auto old = params::getRaw(before, id_, scope_);
    if (! old)
        return nullptr; // the scope does not fit: apply() changes nothing
    return raw(id_, scope_, *old, coalesce_);
}

bool SetParam::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetParam || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetParam&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.id_ == id_ && o.scope_ == scope_;
}

// ---- steps
bool StepAt::valid() const noexcept
{
    return scene.valid() && pattern.valid() && track.valid() && step >= 0 && step < base::kStepsPerPattern;
}

void SetStepCell::apply(model::Project& project)
{
    if (at_.valid())
        patternAt(project, at_).cells[index(at_.track.value())][index(at_.step)] = cell_;
}

std::unique_ptr<Command> SetStepCell::inverse(const model::Project& before) const
{
    if (! at_.valid())
        return nullptr;
    return std::make_unique<SetStepCell>(at_, patternAt(before, at_).cells[index(at_.track.value())][index(at_.step)],
                                         coalesce_);
}

bool SetStepCell::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetStepCell || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetStepCell&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.at_ == at_;
}

void SetStepCell::collectChanges(ChangeSet& changes) const { changes.add(stepChange(Structure::Cells, at_)); }

std::string_view SetStepLock::label() const
{
    const auto* spec = params::forLock(slot_);
    return spec != nullptr ? spec->label : std::string_view("LOCK");
}

void SetStepLock::apply(model::Project& project)
{
    if (! at_.valid() || slot_ >= model::LockSlot::Count_)
        return;
    auto& pattern = patternAt(project, at_);
    const auto step = static_cast<std::uint8_t>(at_.step), track = static_cast<std::uint8_t>(at_.track.value());
    if (! lock_)
    {
        pattern.clearLock(step, track, slot_);
        return;
    }
    const auto* spec = params::forLock(slot_);
    const double value = raw_ || spec == nullptr ? lock_->value : spec->clamp(lock_->value);
    pattern.setLock({step, track, slot_, value, lock_->change});
}

std::unique_ptr<Command> SetStepLock::inverse(const model::Project& before) const
{
    if (! at_.valid() || slot_ >= model::LockSlot::Count_)
        return nullptr;
    std::optional<Lock> old;
    if (const auto* l = patternAt(before, at_).lock(at_.step, at_.track.value(), slot_))
        old = Lock {l->value, l->change};
    auto cmd = std::make_unique<SetStepLock>(at_, slot_, old, coalesce_);
    cmd->raw_ = true; // restores the stored value as it was
    return cmd;
}

bool SetStepLock::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetStepLock || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetStepLock&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.at_ == at_ && o.slot_ == slot_;
}

void SetStepLock::collectChanges(ChangeSet& changes) const { changes.add(stepChange(Structure::Locks, at_)); }

// ---- exchange slots
ExchangeSlot<model::Scene> sceneSlot(base::SceneIndex scene) noexcept
{
    return {[](model::Project& p, const StructuralChange& w) noexcept -> model::Scene&
            { return p.scenes[index(w.scope.scene.value())]; },
            {Structure::Scene, base::Scope::ofScene(scene), {}}};
}

ExchangeSlot<model::Track> trackSlot(base::SceneIndex scene, base::TrackIndex track) noexcept
{
    return {[](model::Project& p, const StructuralChange& w) noexcept -> model::Track&
            { return p.scenes[index(w.scope.scene.value())].tracks[index(w.scope.track.value())]; },
            {Structure::Track, base::Scope::ofTrack(scene, track), {}}};
}

ExchangeSlot<model::Pattern> patternSlot(base::SceneIndex scene, base::PatternIndex pattern) noexcept
{
    return {[](model::Project& p, const StructuralChange& w) noexcept -> model::Pattern&
            { return p.scenes[index(w.scope.scene.value())].patterns[index(w.pattern.value())]; },
            {Structure::Pattern, base::Scope::ofScene(scene), pattern}};
}

ExchangeSlot<model::Arrangement> arrangementSlot() noexcept
{
    return {[](model::Project& p, const StructuralChange&) noexcept -> model::Arrangement& { return p.arrangement; },
            {Structure::Arrangement, base::Scope::project(), {}}};
}

// ---- CommandGroup
void CommandGroup::add(std::unique_ptr<Command> child)
{
    if (child)
        children_.push_back(std::move(child));
}

bool CommandGroup::addOrMerge(std::unique_ptr<Command> child)
{
    if (! child)
        return false;
    if (! children_.empty() && children_.back()->absorbs(*child))
        return true;
    children_.push_back(std::move(child));
    return false;
}

void CommandGroup::reverse() noexcept { std::reverse(children_.begin(), children_.end()); }

void CommandGroup::apply(model::Project& project)
{
    for (auto& child : children_)
        child->apply(project);
}

std::unique_ptr<Command> CommandGroup::inverse(const model::Project& before) const
{
    auto inv = std::make_unique<CommandGroup>(label_);
    inv->children_.reserve(children_.size());
    for (auto it = children_.rbegin(); it != children_.rend(); ++it)
        inv->add((*it)->inverse(before));
    if (inv->empty())
        return nullptr;
    return inv;
}

void CommandGroup::collectChanges(ChangeSet& changes) const
{
    for (const auto& child : children_)
        child->collectChanges(changes);
}

std::size_t CommandGroup::sizeBytes() const
{
    std::size_t bytes = sizeof(*this) + heapBytes(label_) + children_.capacity() * sizeof(children_[0]);
    for (const auto& child : children_)
        bytes += child->sizeBytes();
    return bytes;
}

std::unique_ptr<CommandGroup> CommandGroup::applyWithInverse(model::Project& project)
{
    std::vector<std::unique_ptr<Command>> inverses;
    inverses.reserve(children_.size());
    for (auto& child : children_)
        if (auto inv = applyAndInvert(*child, project))
            inverses.push_back(std::move(inv));
    if (inverses.empty())
        return nullptr;
    auto group = std::make_unique<CommandGroup>(label_);
    group->children_.reserve(inverses.size());
    for (auto it = inverses.rbegin(); it != inverses.rend(); ++it)
        group->children_.push_back(std::move(*it));
    return group;
}

void collectExchanged(const Command& cmd, ChangeSet& out)
{
    if (cmd.kind() == CommandKind::Group)
    {
        for (const auto& child : static_cast<const CommandGroup&>(cmd).children())
            collectExchanged(*child, out);
        return;
    }
    if (cmd.kind() == CommandKind::Exchange)
        cmd.collectChanges(out); // an Exchange's change is its slot
}

std::unique_ptr<Command> applyAndInvert(Command& cmd, model::Project& project)
{
    if (cmd.kind() == CommandKind::Group)
        return static_cast<CommandGroup&>(cmd).applyWithInverse(project);
    auto inv = cmd.inverse(project);
    cmd.apply(project);
    return inv;
}
} // namespace edit
