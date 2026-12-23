// The general commands (plan §4.3). Domain operations (paste, clear, copy track, recording…) are built from these:
//
//   SetParam      one parameter of the catalogue at a scope — the whole knob/lock/MIDI/LFO path; its inverse holds
//                 the model's raw value, so undo is exact even for values between the knob's steps
//   SetStepCell   one step cell of a pattern
//   SetStepLock   set or clear one step lock
//   Exchange<T>   undo by exchange: a sub-tree (scene, track, pattern…) prepared anywhere (a worker) is swapped into
//                 the model; the inverse swaps it back. Undo and redo are bit-exact and copy nothing on the message
//                 thread; the UndoStack charges the held sub-tree's deep size.
//   CommandGroup  many commands as one undo step (a recording pass, a multi-cell edit)
#pragma once

#include "base/Types.h"
#include "edit/Command.h"
#include "edit/DeepSize.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace edit
{
enum class Coalesce : bool
{
    No = false,
    Yes = true,
};

class SetParam final : public Command
{
public:
    // `value` in the parameter's unit; apply() clamps it (params::set).
    SetParam(params::ParamId id, base::Scope scope, double value, Coalesce coalesce = Coalesce::Yes) noexcept
        : Command(CommandKind::SetParam), id_(id), scope_(scope), value_(value), coalesce_(coalesce)
    {
    }
    // A value in the model's own unit, written as is (what an inverse holds).
    static std::unique_ptr<SetParam> raw(params::ParamId id, base::Scope scope, double modelValue, Coalesce coalesce);

    params::ParamId id() const noexcept { return id_; }
    base::Scope scope() const noexcept { return scope_; }
    double value() const noexcept { return value_; }
    bool isRaw() const noexcept { return raw_; }
    bool changed() const noexcept { return changed_; }

    std::string_view label() const override { return params::spec(id_).label; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet& changes) const override { changes.add(ParamChange{id_, scope_}); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    params::ParamId id_;
    base::Scope scope_;
    double value_;
    Coalesce coalesce_;
    bool raw_ = false;
    bool changed_ = false;
};

// Where a step lives.
struct StepAt
{
    base::SceneIndex scene{};
    base::PatternIndex pattern{};
    base::TrackIndex track{};
    int step = 0; // 0 … kStepsPerPattern − 1
    friend bool operator==(const StepAt&, const StepAt&) = default;
    bool valid() const noexcept;
};

class SetStepCell final : public Command
{
public:
    SetStepCell(StepAt at, model::StepCell cell, Coalesce coalesce = Coalesce::Yes) noexcept
        : Command(CommandKind::SetStepCell), at_(at), cell_(cell), coalesce_(coalesce)
    {
    }
    std::string_view label() const override { return "STEP"; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    StepAt at_;
    model::StepCell cell_;
    Coalesce coalesce_;
};

// Sets a lock (a value) or clears it (nullopt). The value is the locked parameter's (ParamSpec unit, clamped).
class SetStepLock final : public Command
{
public:
    struct Lock
    {
        double value = 0.0;
        model::LockChange change = model::LockChange::Revert;
        friend bool operator==(const Lock&, const Lock&) = default;
    };
    SetStepLock(StepAt at, model::LockSlot slot, std::optional<Lock> lock, Coalesce coalesce = Coalesce::Yes) noexcept
        : Command(CommandKind::SetStepLock), at_(at), slot_(slot), lock_(lock), coalesce_(coalesce)
    {
    }
    std::string_view label() const override;
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    StepAt at_;
    model::LockSlot slot_;
    std::optional<Lock> lock_;
    Coalesce coalesce_;
    bool raw_ = false; // an inverse: the stored value as it was, not clamped
};

// Sets the active pattern at Global, Scene, or Track scope (PR-TWL-01).
class SetPatternForScope final : public Command
{
public:
    struct RoutingSnapshot
    {
        model::PatternScope scope = model::PatternScope::Global;
        int currentPattern = 0;
        std::array<std::uint8_t, base::kScenes> scenePatterns{};
        std::array<std::array<std::uint8_t, base::kTracks>, base::kScenes> trackPatterns{};
        friend bool operator==(const RoutingSnapshot&, const RoutingSnapshot&) = default;
    };

    SetPatternForScope(model::PatternScope scope, int scene, int track, int pattern,
                       Coalesce coalesce = Coalesce::No) noexcept;

    model::PatternScope scope() const noexcept { return scope_; }
    int scene() const noexcept { return scene_; }
    int track() const noexcept { return track_; }
    int pattern() const noexcept { return pattern_; }

    std::string_view label() const override;
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    SetPatternForScope(model::PatternScope scope, int scene, int track, int pattern, Coalesce coalesce,
                       RoutingSnapshot restore) noexcept;

    model::PatternScope scope_;
    int scene_;
    int track_;
    int pattern_;
    Coalesce coalesce_;
    std::optional<RoutingSnapshot> restore_;
};

// Replaces one RackBus strip (project.scenes[bus].bus; clamping volume 0..127, pan -64..64, sendA/B 0..127,
// colour -1..15, launchMode). The (scene, bus, ...) constructor ignores `scene` for call-site compatibility.
class SetRackBus final : public Command
{
public:
    SetRackBus(int bus, model::RackBus value, Coalesce coalesce = Coalesce::Yes);
    SetRackBus(int scene, int bus, model::RackBus value, Coalesce coalesce = Coalesce::Yes);

    int scene() const noexcept { return bus_; }
    int bus() const noexcept { return bus_; }
    const model::RackBus& value() const noexcept { return value_; }

    std::string_view label() const override { return "RACK BUS"; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this) + heapBytes(value_); }

private:
    SetRackBus(int bus, model::RackBus value, Coalesce coalesce, bool raw);

    int bus_;
    model::RackBus value_;
    Coalesce coalesce_;
    bool raw_ = false;
};

// Atomically updates project-global single-owner Prophet-6 AFS settings (project.settings.afs),
// clamping targetKind, targetRack (0..15), and sendTrack (-1..15).
class SetProjectAfs final : public Command
{
public:
    explicit SetProjectAfs(model::AfsSettings value, Coalesce coalesce = Coalesce::No) noexcept;

    const model::AfsSettings& value() const noexcept { return value_; }

    std::string_view label() const override { return "ANALOG FILTER"; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    SetProjectAfs(model::AfsSettings value, Coalesce coalesce, bool raw) noexcept;

    model::AfsSettings value_;
    Coalesce coalesce_;
    bool raw_ = false;
};

// Replaces a pattern's polymeter/polyrhythm track loop geometry (project.scenes[scene].patterns[pattern].trackLoops).
class SetTrackLoops final : public Command
{
public:
    SetTrackLoops(int scene, int pattern, model::TrackLoops value, Coalesce coalesce = Coalesce::Yes) noexcept;

    int scene() const noexcept { return scene_; }
    int pattern() const noexcept { return pattern_; }
    const model::TrackLoops& value() const noexcept { return value_; }

    std::string_view label() const override { return "TRACK LOOP"; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    SetTrackLoops(int scene, int pattern, model::TrackLoops value, Coalesce coalesce, bool raw) noexcept;

    int scene_;
    int pattern_;
    model::TrackLoops value_;
    Coalesce coalesce_;
    bool raw_ = false;
};

// Replaces a pattern's probability and trig-condition tables (project.scenes[scene].patterns[pattern].stepExtras).
class SetStepExtras final : public Command
{
public:
    SetStepExtras(int scene, int pattern, model::PatternStepExtras value, Coalesce coalesce = Coalesce::Yes);

    int scene() const noexcept { return scene_; }
    int pattern() const noexcept { return pattern_; }
    const model::PatternStepExtras& value() const noexcept { return value_; }

    std::string_view label() const override { return "STEP EXTRAS"; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this) + heapBytes(value_); }

private:
    SetStepExtras(int scene, int pattern, model::PatternStepExtras value, Coalesce coalesce, bool raw);

    int scene_;
    int pattern_;
    model::PatternStepExtras value_;
    Coalesce coalesce_;
    bool raw_ = false;
};

// A slot of the model a sub-tree can be exchanged with, and the change that exchanging it is.
template <typename T> struct ExchangeSlot
{
    T& (*get)(model::Project&, const StructuralChange& where) noexcept;
    StructuralChange where;
};

ExchangeSlot<model::Scene> sceneSlot(base::SceneIndex scene) noexcept;
ExchangeSlot<model::Track> trackSlot(base::SceneIndex scene, base::TrackIndex track) noexcept;
ExchangeSlot<model::Pattern> patternSlot(base::SceneIndex scene, base::PatternIndex pattern) noexcept;
ExchangeSlot<model::Arrangement> arrangementSlot() noexcept;

template <typename T> class Exchange final : public Command
{
public:
    Exchange(std::string_view label, ExchangeSlot<T> slot, std::unique_ptr<T> value)
        : Exchange(label, slot, std::shared_ptr<T>(std::move(value)))
    {
    }

    std::string_view label() const override { return label_; }
    void apply(model::Project& project) override
    {
        using std::swap;
        swap(slot_.get(project, slot_.where), *held_);
    }
    // Shares the holder: after apply() it holds what the model had, and applying the inverse swaps it back.
    std::unique_ptr<Command> inverse(const model::Project&) const override
    {
        return std::unique_ptr<Command>(new Exchange(label_, slot_, held_));
    }
    void collectChanges(ChangeSet& changes) const override { changes.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + deepSize(*held_); }
    const T& held() const noexcept { return *held_; }

private:
    Exchange(std::string_view label, ExchangeSlot<T> slot, std::shared_ptr<T> held)
        : Command(CommandKind::Exchange), label_(label), slot_(slot), held_(std::move(held))
    {
    }
    std::string_view label_; // a literal (outlives the command)
    ExchangeSlot<T> slot_;
    std::shared_ptr<T> held_;
};

template <typename T>
std::unique_ptr<Command> makeExchange(std::string_view label, ExchangeSlot<T> slot, std::unique_ptr<T> value)
{
    return std::make_unique<Exchange<T>>(label, slot, std::move(value));
}

// The only command of kind Group (applyAndInvert() relies on it).
class CommandGroup final : public Command
{
public:
    explicit CommandGroup(std::string label = "RECORD") : Command(CommandKind::Group), label_(std::move(label)) {}

    void add(std::unique_ptr<Command> child);
    // add(), unless the last child absorbs `child`: within one undo step merging consecutive inverses of the same
    // target is always exact, so no time window applies. True when it merged.
    bool addOrMerge(std::unique_ptr<Command> child);
    // The bus records a pass's inverses in execution order and reverses them when the pass ends.
    void reverse() noexcept;

    bool empty() const noexcept { return children_.empty(); }
    std::size_t size() const noexcept { return children_.size(); }
    const std::vector<std::unique_ptr<Command>>& children() const noexcept { return children_; }

    std::string_view label() const override { return label_; }
    void apply(model::Project&) override;
    // Every child's inverse against `before`, reversed: exact for value-setting children. The bus instead applies a
    // group with applyAndInvert(), which takes each child's inverse just before that child (exact for any children).
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override;

    // Applies the children in order, each inverse taken just before its child; the group that undoes it all
    // (children reversed), or nullptr when no child had an inverse.
    std::unique_ptr<CommandGroup> applyWithInverse(model::Project&);

private:
    std::string label_;
    std::vector<std::unique_ptr<Command>> children_;
};

// What the bus does with every command: its inverse against the state before it, then apply (groups child by child).
std::unique_ptr<Command> applyAndInvert(Command&, model::Project&);

// The sub-trees `cmd` exchanges whole (its Exchange commands, also inside groups): each one's slot change
// (Structure::Scene for a scene, Structure::Track for a track, …) is added to `out`. A paste, a swap, a reset, an
// import and their inverses replace a scene or a track this way; value edits (SetValue, SetParam) do not.
void collectExchanged(const Command& cmd, ChangeSet& out);
} // namespace edit
