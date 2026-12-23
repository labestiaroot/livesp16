// Commands (plan §4.3; v1 core/commands ported): every edit of the document is a Command the CommandBus applies on the
// message thread. Undo is "execute the inverse": the bus takes a command's inverse against the state just before it,
// applies it, and keeps the inverse on the UndoStack — small value commands, never model snapshots (large sub-trees go
// by exchange, Exchange<T>). Merging is dispatched on kind(), not dynamic_cast.
#pragma once

#include "edit/ChangeSet.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>

namespace model
{
struct Project;
}

namespace edit
{
enum class CommandKind : std::uint8_t
{
    SetParam,
    SetStepCell,
    SetStepLock,
    Exchange,
    Group,
    SetValue, // edit/SetValue.h: one model value replaced (a field or a small sub-struct)
    SetPatternForScope,
    SetRackBus,
    SetProjectAfs,
    SetTrackLoops,
    SetStepExtras,
    Other, // a domain command of its own
};

class Command
{
public:
    explicit Command(CommandKind kind) noexcept : kind_(kind) {}
    virtual ~Command() = default;
    Command(const Command&) = delete;
    Command& operator=(const Command&) = delete;

    CommandKind kind() const noexcept { return kind_; }
    virtual std::string_view label() const = 0; // the undo label (manual wording)
    virtual void apply(model::Project&) = 0;
    // The command that undoes this one, taken against `before` = the state just before apply(); nullptr when the
    // command cannot be undone (or changes nothing undoable).
    virtual std::unique_ptr<Command> inverse(const model::Project& before) const = 0;
    // Coalescing (UndoStack, CommandGroup): `newer` is the inverse of a later edit, which would run before this one.
    // True when this one already restores everything `newer` restores (the same parameter, the same cell…), so
    // `newer` can be dropped.
    virtual bool absorbs(const Command& newer) const
    {
        (void)newer;
        return false;
    }
    virtual void collectChanges(ChangeSet&) const = 0;
    // Bytes this command keeps alive (for the UndoStack cap).
    virtual std::size_t sizeBytes() const = 0;

private:
    CommandKind kind_;
};

// RAII handle of an observer registration: destroying (or reset()) unsubscribes. Move-only.
class Subscription
{
public:
    Subscription() = default;
    explicit Subscription(std::function<void()> cancel) : cancel_(std::move(cancel)) {}
    Subscription(Subscription&& other) noexcept : cancel_(std::exchange(other.cancel_, {})) {}
    Subscription& operator=(Subscription&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            cancel_ = std::exchange(other.cancel_, {});
        }
        return *this;
    }
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;
    ~Subscription() { reset(); }
    void reset()
    {
        if (cancel_)
            std::exchange(cancel_, {})();
    }
    bool active() const noexcept { return static_cast<bool>(cancel_); }

private:
    std::function<void()> cancel_;
};
} // namespace edit
