// The command bus (plan §4.3; v1 CommandBus ported): owns the document and its undo history. Message thread only.
//
//   execute(cmd): inverse against the model before → apply → the apply hook (domain::EngineSync: engine messages or a
//   SceneImage rebuild) with what it touched → the batch for observers (flush(), once per UI-loop iteration) → the
//   dirty chunks for the saver → the inverse onto the UndoStack (coalescing), or into the open group.
//   undo()/redo() run the stored inverse through exactly the same path.
//
// A group (beginGroup/endGroup) is one undo step: a recording pass (SHIFT+REC undoes the last pass), a multi-cell
// edit. Inside it, consecutive inverses of the same target merge with no time window; undo() ends an open group first.
//
// The guard (setGuard) may refuse a command before it runs — a new one, or the history entry undo() / redo() would run
// next (that entry stays where it is) — e.g. a swap that would move a live take off its track.
#pragma once

#include "edit/ChangeSet.h"
#include "edit/Command.h"
#include "edit/UndoStack.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace model
{
struct Project;
}

namespace edit
{
class CommandGroup;

class CommandBus
{
public:
    using ApplyHook = std::function<void(const ChangeSet&, const model::Project&)>;
    using Observer = std::function<void(const ChangeSet&)>;
    using Clock = std::function<double()>; // milliseconds, monotonic
    using Guard = std::function<bool(const Command&)>; // true: refused, it does not run

    explicit CommandBus(std::unique_ptr<model::Project> project = nullptr); // null: a new project
    ~CommandBus();
    CommandBus(const CommandBus&) = delete;
    CommandBus& operator= (const CommandBus&) = delete;

    const model::Project& project() const noexcept { return *project_; }
    // The document is replaced (open, new, import): the history is cleared, the state is clean, nothing is dirty,
    // observers and the hook hear Structure::Project. Returns the previous document.
    std::unique_ptr<model::Project> replaceProject(std::unique_ptr<model::Project> project);
    // +1 per replaceProject(): a part that keeps what belongs to the document (the plug-in host's states) can tell it
    // is another one before observers hear it at the next flush().
    std::uint64_t generation() const noexcept { return generation_; }
    // +1 per document mutation (replaceProject, execute/undo/redo, markModified): initialized to 1 so default-0 caches miss.
    std::uint64_t revision() const noexcept { return revision_; }

    bool execute(std::unique_ptr<Command> cmd); // false: null, or refused by the guard
    bool undo();                                // false: nothing to undo, or refused by the guard
    bool redo();
    bool canUndo() const noexcept { return history_.canUndo() || openGroupHasEdits(); }
    bool canRedo() const noexcept { return history_.canRedo(); }
    std::string_view undoLabel() const noexcept;
    std::string_view redoLabel() const noexcept { return history_.redoLabel(); }

    void beginGroup(std::string label); // ends an open one first
    void endGroup();
    bool inGroup() const noexcept { return group_ != nullptr; }

    // Saved: the current state is clean.
    void checkpoint() noexcept { history_.checkpoint(); }
    // A background save: the state it snapshots (the top entry sealed: no later edit merges into it), and once written,
    // that state is the clean one (edits made meanwhile stay unsaved).
    std::uint64_t beginCheckpoint() noexcept
    {
        history_.seal();
        return history_.state();
    }
    void checkpointAt(std::uint64_t state) noexcept { history_.markCleanAt(state); }
    // The document differs from its bundle without an edit (an autosave copy restored at start-up, a failed save):
    // dirty, with these chunks to write.
    void markModified(const DirtyChunks& chunks) noexcept
    {
        history_.touch();
        chunks_.merge(chunks);
        ++revision_;
    }
    bool dirty() const noexcept { return history_.dirty(); }
    // The bundle chunks changed since the last call (autosave and save write only these).
    DirtyChunks takeDirtyChunks() noexcept;
    const DirtyChunks& dirtyChunks() const noexcept { return chunks_; }

    void setApplyHook(ApplyHook hook) { hook_ = std::move(hook); }
    void setGuard(Guard guard) { guard_ = std::move(guard); } // null: everything runs
    void setClock(Clock clock);
    // Observers hear the normalised batch of everything applied since the last flush(); ones added during a delivery
    // hear the next batch, ones removed during it are skipped at once.
    Subscription subscribe(Observer observer);
    void flush();
    bool pending() const noexcept { return ! batch_.empty(); }

    UndoStack& history() noexcept { return history_; }
    const UndoStack& history() const noexcept { return history_; }

private:
    struct Entry
    {
        std::uint64_t id;
        Observer fn;
        bool live = true;
    };

    std::unique_ptr<Command> run(Command& cmd);
    void publish(const ChangeSet& changes);
    void record(std::unique_ptr<Command> inverse);
    void closeGroup();
    bool openGroupHasEdits() const noexcept;
    void unsubscribe(std::uint64_t id);

    std::unique_ptr<model::Project> project_;
    UndoStack history_;
    Clock clock_;
    ApplyHook hook_;
    Guard guard_;
    ChangeSet scratch_, batch_, delivering_;
    DirtyChunks chunks_ {};
    std::unique_ptr<CommandGroup> group_;
    std::uint64_t groupStart_ = 0; // the state id before the open group's first edit
    std::vector<std::unique_ptr<Entry>> observers_;
    std::uint64_t nextObserver_ = 1;
    std::uint64_t generation_ = 0;
    std::uint64_t revision_ = 1;
    int deliveringDepth_ = 0;
    bool needsCompact_ = false;
    std::shared_ptr<CommandBus*> self_; // last: destroyed first, so subscriptions see the bus gone
};
} // namespace edit
