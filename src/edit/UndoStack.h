// The undo history (v1 core/commands/UndoStack, ported; plan §4.3): two stacks of small inverse commands — never model
// snapshots — with a memory cap (256 MB, accounted from each command's actual sizeBytes, never capacity),
// coalescing (the same target within 1 s) and a save checkpoint for the dirty state. Message thread only; the
// CommandBus is its only writer.
//
// Undo is "execute the inverse": undo()/redo() hand the entry to a runner (the bus applies it, publishes the changes
// and returns the inverse of what it just did), and the runner's result becomes the opposite stack's entry.
//
// Dirty tracking uses state ids: every recorded edit produces a new id, an entry remembers the id it restores, and
// checkpoint() remembers the current id. dirty() is "current id != checkpoint id", so undoing past a save marks the
// document dirty again and redoing back to it marks it clean — eviction and redo truncation need no index arithmetic.
#pragma once

#include "edit/Command.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string_view>

namespace edit
{
class UndoStack
{
public:
    static constexpr std::size_t kDefaultCapBytes = std::size_t {256} << 20;
    static constexpr double kCoalesceWindowMs = 1000.0;

    // Applies the command and returns its inverse (nullptr: the entry is consumed without a counterpart).
    using Runner = std::function<std::unique_ptr<Command>(Command&)>;

    explicit UndoStack(std::size_t capBytes = kDefaultCapBytes) : cap_(capBytes) {}

    // Records the inverse of a new edit: clears the redo stack, then evicts the oldest entries beyond the cap (the
    // newest entry is always kept, even when it alone exceeds the cap). It never coalesces with the next edit.
    void push(std::unique_ptr<Command> inverse);
    // push() of an inverse that restores state id `restores` (a group recorded since that state; see touch()).
    void push(std::unique_ptr<Command> inverse, std::uint64_t restores);
    // As push(), but first tries to coalesce: when the top entry is not sealed, was recorded or last merged at most
    // kCoalesceWindowMs ago and absorbs the new inverse, the new one is dropped (the older one already restores the
    // state before both edits). True when it merged.
    bool pushOrMerge(std::unique_ptr<Command> inverse, double nowMs);

    bool undo(const Runner& run); // false when there is nothing to undo
    bool redo(const Runner& run);

    bool canUndo() const noexcept { return ! undo_.empty(); }
    bool canRedo() const noexcept { return ! redo_.empty(); }
    // The entry undo() / redo() would run next (null: none).
    const Command* nextUndo() const noexcept { return undo_.empty() ? nullptr : undo_.back().cmd.get(); }
    const Command* nextRedo() const noexcept { return redo_.empty() ? nullptr : redo_.back().cmd.get(); }
    std::string_view undoLabel() const noexcept; // "" when empty
    std::string_view redoLabel() const noexcept;
    std::size_t undoDepth() const noexcept { return undo_.size(); }
    std::size_t redoDepth() const noexcept { return redo_.size(); }

    void clear();     // both stacks (project open); dirty() unchanged
    void clearRedo(); // a new edit that bypasses push() (an open group)
    // Marks an edit that bypasses push() (recorded into an open group): the state changed.
    void touch() noexcept { state_ = nextState_++; }
    std::uint64_t state() const noexcept { return state_; }
    void checkpoint() noexcept; // on save: the current state is clean; seals the top entry
    void markClean() noexcept { clean_ = state_; }
    // A save that wrote state id `state` finished (a background save: edits may have come since).
    void markCleanAt(std::uint64_t state) noexcept { clean_ = state; }
    bool dirty() const noexcept { return state_ != clean_; }
    void seal() noexcept; // the top entry no longer coalesces with the next edit

    std::size_t bytes() const noexcept { return bytes_; }
    std::size_t capBytes() const noexcept { return cap_; }
    void setCapBytes(std::size_t cap); // evicts at once when lowered
    std::uint64_t evicted() const noexcept { return evicted_; } // entries dropped by enforceCap, never reset by clear

private:
    struct Entry
    {
        std::unique_ptr<Command> cmd;
        std::size_t bytes = 0;
        std::uint64_t restores = 0; // the state id the model is in after running cmd
        double lastMs = 0;          // recorded or last merged
        bool sealed = false;        // never coalesces again (undo/redo/checkpoint boundary)
    };

    void pushEntry(std::deque<Entry>& stack, std::unique_ptr<Command> cmd, std::uint64_t restores, double nowMs,
                   bool sealed);
    bool transfer(std::deque<Entry>& from, std::deque<Entry>& to, const Runner& run);
    void dropAll(std::deque<Entry>& stack) noexcept;
    void enforceCap(bool newestOnUndo) noexcept;

    std::deque<Entry> undo_, redo_; // back() = next to undo / redo
    std::size_t cap_;
    std::size_t bytes_ = 0;
    std::uint64_t state_ = 0, clean_ = 0, nextState_ = 1;
    std::uint64_t evicted_ = 0;
};
} // namespace edit
