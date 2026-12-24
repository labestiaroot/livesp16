#include "edit/Commands.h"

#include <algorithm>

namespace edit
{
namespace
{
std::size_t index(int v) noexcept
{
    return static_cast<std::size_t>(v);
}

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
    changed_ = raw_ ? params::setRaw(project, id_, scope_, value_) : params::set(project, id_, scope_, value_);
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

void SetStepCell::collectChanges(ChangeSet& changes) const
{
    changes.add(stepChange(Structure::Cells, at_));
}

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
    const model::LockChange change =
        (! raw_ && static_cast<std::uint8_t>(lock_->change) > static_cast<std::uint8_t>(model::LockChange::Ring))
            ? model::LockChange::Revert
            : lock_->change;
    pattern.setLock({step, track, slot_, value, change});
}

std::unique_ptr<Command> SetStepLock::inverse(const model::Project& before) const
{
    if (! at_.valid() || slot_ >= model::LockSlot::Count_)
        return nullptr;
    std::optional<Lock> old;
    if (const auto* l = patternAt(before, at_).lock(at_.step, at_.track.value(), slot_))
        old = Lock{l->value, l->change};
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

void SetStepLock::collectChanges(ChangeSet& changes) const
{
    changes.add(stepChange(Structure::Locks, at_));
}

// ---- PR-TWL-01: 3-scope patterns & RackBus routing
namespace
{
int clampScene(int scene) noexcept
{
    return std::clamp(scene, 0, base::kScenes - 1);
}
int clampTrack(int track) noexcept
{
    return std::clamp(track, 0, base::kTracks - 1);
}
int clampPattern(int pattern) noexcept
{
    return std::clamp(pattern, 0, base::kPatterns - 1);
}
int clampBus(int bus) noexcept
{
    return std::clamp(bus, 0, base::kRacks - 1);
}

model::RackBus clampRackBus(model::RackBus bus)
{
    bus.colour = std::clamp(bus.colour, -1, model::kPaletteColours - 1);
    bus.volume = std::clamp(bus.volume, 0, 127);
    bus.pan = std::clamp(bus.pan, -64, 64);
    bus.sendA = std::clamp(bus.sendA, 0, 127);
    bus.sendB = std::clamp(bus.sendB, 0, 127);
    bus.launchMode =
        (bus.launchMode == model::LaunchMode::Exclusive) ? model::LaunchMode::Exclusive : model::LaunchMode::Layered;
    return bus;
}

model::AfsSettings clampProjectAfs(model::AfsSettings afs) noexcept
{
    const auto kindVal = static_cast<std::uint8_t>(afs.targetKind);
    if (kindVal > static_cast<std::uint8_t>(model::AfsTargetKind::Track))
        afs.targetKind = model::AfsTargetKind::Master;
    const auto routeVal = static_cast<std::uint8_t>(afs.routeMode);
    if (routeVal > static_cast<std::uint8_t>(model::AfsRouteMode::Master))
        afs.routeMode = model::AfsRouteMode::Off;
    afs.sendMode = std::clamp(afs.sendMode, 0, 1);
    afs.targetRack = std::clamp(afs.targetRack, 0, base::kRacks - 1);
    afs.sendTrack = std::clamp(afs.sendTrack, -1, base::kTracks - 1);
    if (afs.routeMode == model::AfsRouteMode::Master)
    {
        afs.targetKind = model::AfsTargetKind::Master;
        afs.targetRack = 0;
        afs.sendTrack = -1;
    }
    else if (afs.targetKind == model::AfsTargetKind::Master)
    {
        if (afs.sendTrack >= 0 && afs.routeMode != model::AfsRouteMode::Off)
            afs.targetKind = model::AfsTargetKind::Track;
        else
        {
            afs.targetRack = 0;
            afs.sendTrack = -1;
        }
    }
    else if (afs.targetKind == model::AfsTargetKind::Rack)
    {
        afs.sendTrack = -1;
    }
    else if (afs.sendTrack < 0)
    {
        afs.targetKind = model::AfsTargetKind::Master;
        afs.targetRack = 0;
    }
    if (afs.targetKind != model::AfsTargetKind::Master)
    {
        if (afs.routeMode == model::AfsRouteMode::Pre)
            afs.sendMode = 0;
        else if (afs.routeMode == model::AfsRouteMode::Post)
            afs.sendMode = 1;
    }
    return afs;
}

model::TrackLoops clampTrackLoops(model::TrackLoops loops) noexcept
{
    for (std::size_t t = 0; t < base::kTracks; ++t)
    {
        if (loops.start[t] >= base::kStepsPerPattern)
            loops.start[t] = static_cast<std::uint8_t>(base::kStepsPerPattern - 1);
        if (loops.length[t] > base::kStepsPerPattern)
            loops.length[t] = static_cast<std::uint8_t>(base::kStepsPerPattern);
        if (static_cast<std::uint8_t>(loops.rate[t]) > static_cast<std::uint8_t>(model::TrackRate::Div4))
            loops.rate[t] = model::TrackRate::Div16;
    }
    if (static_cast<std::uint8_t>(loops.reset) > static_cast<std::uint8_t>(model::PhaseReset::Bars16))
        loops.reset = model::PhaseReset::Free;
    return loops;
}

model::PatternStepExtras sanitizeStepExtras(model::PatternStepExtras extras)
{
    for (std::size_t t = 0; t < base::kTracks; ++t)
    {
        if (extras.trackProb[t] > 100)
            extras.trackProb[t] = 100;
        if (static_cast<int>(extras.trackCond[t]) >= model::kStepConditionCount)
            extras.trackCond[t] = model::StepCondition::Always;
    }
    std::erase_if(extras.overrides, [](const model::StepModifier& ov) noexcept
                  { return ov.step >= base::kStepsPerPattern || ov.track >= base::kTracks; });
    for (auto& ov : extras.overrides)
    {
        if (ov.prob > 100)
            ov.prob = 100;
        if (static_cast<int>(ov.cond) >= model::kStepConditionCount)
            ov.cond = model::StepCondition::Always;
    }
    std::stable_sort(extras.overrides.begin(), extras.overrides.end(), model::StepModifier::before);
    auto last = std::unique(extras.overrides.begin(), extras.overrides.end(),
                            [](const model::StepModifier& a, const model::StepModifier& b) noexcept
                            { return a.step == b.step && a.track == b.track; });
    extras.overrides.erase(last, extras.overrides.end());
    extras.pruneDefaultOverrides();
    return extras;
}

SetPatternForScope::RoutingSnapshot captureRouting(const model::Project& p) noexcept
{
    SetPatternForScope::RoutingSnapshot snap;
    snap.scope = p.settings.patternScope;
    snap.currentPattern = p.settings.currentPattern;
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto si = index(s);
        snap.scenePatterns[si] = p.scenes[si].scenePattern;
        snap.trackPatterns[si] = p.scenes[si].trackPatterns;
    }
    return snap;
}
} // namespace

SetPatternForScope::SetPatternForScope(model::PatternScope scope, int scene, int track, int pattern,
                                       Coalesce coalesce) noexcept
    : Command(CommandKind::SetPatternForScope), scope_(scope), scene_(clampScene(scene)), track_(clampTrack(track)),
      pattern_(clampPattern(pattern)), coalesce_(coalesce)
{
}

SetPatternForScope::SetPatternForScope(model::PatternScope scope, int scene, int track, int pattern, Coalesce coalesce,
                                       RoutingSnapshot restore) noexcept
    : Command(CommandKind::SetPatternForScope), scope_(scope), scene_(clampScene(scene)), track_(clampTrack(track)),
      pattern_(clampPattern(pattern)), coalesce_(coalesce), restore_(restore)
{
}

std::string_view SetPatternForScope::label() const
{
    switch (scope_)
    {
    case model::PatternScope::Global:
        return "GLOBAL PATTERN";
    case model::PatternScope::Scene:
        return "SCENE PATTERN";
    case model::PatternScope::Track:
        return "TRACK PATTERN";
    }
    return "PATTERN";
}

void SetPatternForScope::apply(model::Project& project)
{
    if (restore_)
    {
        project.settings.patternScope = restore_->scope;
        project.settings.currentPattern = restore_->currentPattern;
        for (int s = 0; s < base::kScenes; ++s)
        {
            const auto si = index(s);
            project.scenes[si].scenePattern = restore_->scenePatterns[si];
            project.scenes[si].trackPatterns = restore_->trackPatterns[si];
        }
        return;
    }
    const auto pat = static_cast<std::uint8_t>(pattern_);
    project.settings.patternScope = scope_;
    switch (scope_)
    {
    case model::PatternScope::Global:
        project.settings.currentPattern = pattern_;
        for (auto& sc : project.scenes)
        {
            sc.scenePattern = pat;
            sc.trackPatterns.fill(pat);
        }
        break;
    case model::PatternScope::Scene:
        project.scenes[index(scene_)].scenePattern = pat;
        project.scenes[index(scene_)].trackPatterns.fill(pat);
        break;
    case model::PatternScope::Track:
        project.scenes[index(scene_)].trackPatterns[index(track_)] = pat;
        break;
    }
}

std::unique_ptr<Command> SetPatternForScope::inverse(const model::Project& before) const
{
    return std::unique_ptr<Command>(
        new SetPatternForScope(scope_, scene_, track_, pattern_, coalesce_, captureRouting(before)));
}

bool SetPatternForScope::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetPatternForScope || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetPatternForScope&>(newer);
    if (o.coalesce_ != Coalesce::Yes || o.scope_ != scope_)
        return false;
    switch (scope_)
    {
    case model::PatternScope::Global:
        return true;
    case model::PatternScope::Scene:
        return o.scene_ == scene_;
    case model::PatternScope::Track:
        return o.scene_ == scene_ && o.track_ == track_;
    }
    return false;
}

void SetPatternForScope::collectChanges(ChangeSet& changes) const
{
    const base::PatternIndex pat{pattern_};
    changes.add(StructuralChange{Structure::Pattern, base::Scope::project(), pat});
    switch (scope_)
    {
    case model::PatternScope::Global:
        for (int s = 0; s < base::kScenes; ++s)
            changes.add(StructuralChange{Structure::Pattern, base::Scope::ofScene(base::SceneIndex{s}), pat});
        break;
    case model::PatternScope::Scene:
        changes.add(StructuralChange{Structure::Pattern, base::Scope::ofScene(base::SceneIndex{scene_}), pat});
        break;
    case model::PatternScope::Track:
        changes.add(StructuralChange{Structure::Pattern,
                                     base::Scope::ofTrack(base::SceneIndex{scene_}, base::TrackIndex{track_}), pat});
        break;
    }
}

SetRackBus::SetRackBus(int bus, model::RackBus value, Coalesce coalesce)
    : Command(CommandKind::SetRackBus), bus_(clampBus(bus)), value_(clampRackBus(std::move(value))), coalesce_(coalesce)
{
}

SetRackBus::SetRackBus(int /*scene*/, int bus, model::RackBus value, Coalesce coalesce)
    : SetRackBus(bus, std::move(value), coalesce)
{
}

SetRackBus::SetRackBus(int bus, model::RackBus value, Coalesce coalesce, bool raw)
    : Command(CommandKind::SetRackBus), bus_(clampBus(bus)), value_(std::move(value)), coalesce_(coalesce), raw_(raw)
{
}

void SetRackBus::apply(model::Project& project)
{
    project.scenes[index(bus_)].bus = raw_ ? value_ : clampRackBus(value_);
}

std::unique_ptr<Command> SetRackBus::inverse(const model::Project& before) const
{
    return std::unique_ptr<Command>(new SetRackBus(bus_, before.scenes[index(bus_)].bus, coalesce_, true));
}

bool SetRackBus::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetRackBus || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetRackBus&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.bus_ == bus_;
}

void SetRackBus::collectChanges(ChangeSet& changes) const
{
    changes.add(StructuralChange{Structure::RackBus, base::Scope::ofScene(base::SceneIndex{bus_}), {}});
}

SetProjectAfs::SetProjectAfs(model::AfsSettings value, Coalesce coalesce) noexcept
    : Command(CommandKind::SetProjectAfs), value_(clampProjectAfs(value)), coalesce_(coalesce)
{
}

SetProjectAfs::SetProjectAfs(model::AfsSettings value, Coalesce coalesce, bool raw) noexcept
    : Command(CommandKind::SetProjectAfs), value_(value), coalesce_(coalesce), raw_(raw)
{
}

void SetProjectAfs::apply(model::Project& project)
{
    project.settings.afs = raw_ ? value_ : clampProjectAfs(value_);
}

std::unique_ptr<Command> SetProjectAfs::inverse(const model::Project& before) const
{
    return std::unique_ptr<Command>(new SetProjectAfs(before.settings.afs, coalesce_, true));
}

bool SetProjectAfs::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetProjectAfs || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetProjectAfs&>(newer);
    return o.coalesce_ == Coalesce::Yes;
}

void SetProjectAfs::collectChanges(ChangeSet& changes) const
{
    changes.add(StructuralChange{Structure::Afs, base::Scope::project(), {}});
}

SetTrackLoops::SetTrackLoops(int scene, int pattern, model::TrackLoops value, Coalesce coalesce) noexcept
    : Command(CommandKind::SetTrackLoops), scene_(clampScene(scene)), pattern_(clampPattern(pattern)),
      value_(clampTrackLoops(value)), coalesce_(coalesce)
{
}

SetTrackLoops::SetTrackLoops(int scene, int pattern, model::TrackLoops value, Coalesce coalesce, bool raw) noexcept
    : Command(CommandKind::SetTrackLoops), scene_(clampScene(scene)), pattern_(clampPattern(pattern)),
      value_(raw ? value : clampTrackLoops(value)), coalesce_(coalesce)
{
}

void SetTrackLoops::apply(model::Project& project)
{
    project.scenes[index(scene_)].patterns[index(pattern_)].trackLoops = value_;
}

std::unique_ptr<Command> SetTrackLoops::inverse(const model::Project& before) const
{
    return std::unique_ptr<Command>(new SetTrackLoops(
        scene_, pattern_, before.scenes[index(scene_)].patterns[index(pattern_)].trackLoops, coalesce_, /*raw=*/true));
}

bool SetTrackLoops::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetTrackLoops || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetTrackLoops&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.scene_ == scene_ && o.pattern_ == pattern_;
}

void SetTrackLoops::collectChanges(ChangeSet& changes) const
{
    changes.add(StructuralChange{Structure::Pattern, base::Scope::ofScene(base::SceneIndex{scene_}),
                                 base::PatternIndex{pattern_}});
}

SetStepExtras::SetStepExtras(int scene, int pattern, model::PatternStepExtras value, Coalesce coalesce)
    : Command(CommandKind::SetStepExtras), scene_(clampScene(scene)), pattern_(clampPattern(pattern)),
      value_(sanitizeStepExtras(std::move(value))), coalesce_(coalesce)
{
}

SetStepExtras::SetStepExtras(int scene, int pattern, model::PatternStepExtras value, Coalesce coalesce, bool raw)
    : Command(CommandKind::SetStepExtras), scene_(clampScene(scene)), pattern_(clampPattern(pattern)),
      value_(raw ? std::move(value) : sanitizeStepExtras(std::move(value))), coalesce_(coalesce)
{
}

void SetStepExtras::apply(model::Project& project)
{
    project.scenes[index(scene_)].patterns[index(pattern_)].stepExtras = value_;
}

std::unique_ptr<Command> SetStepExtras::inverse(const model::Project& before) const
{
    return std::unique_ptr<Command>(new SetStepExtras(
        scene_, pattern_, before.scenes[index(scene_)].patterns[index(pattern_)].stepExtras, coalesce_, /*raw=*/true));
}

bool SetStepExtras::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetStepExtras || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetStepExtras&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.scene_ == scene_ && o.pattern_ == pattern_;
}

void SetStepExtras::collectChanges(ChangeSet& changes) const
{
    changes.add(StructuralChange{Structure::Cells, base::Scope::ofScene(base::SceneIndex{scene_}),
                                 base::PatternIndex{pattern_}});
}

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

void CommandGroup::reverse() noexcept
{
    std::reverse(children_.begin(), children_.end());
}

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
    std::size_t bytes = sizeof(*this) + heapBytes(label_) + children_.size() * sizeof(children_[0]);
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
    if (cmd.kind() == CommandKind::SetParam && ! static_cast<const SetParam&>(cmd).changed())
        return nullptr;
    return inv;
}
} // namespace edit
