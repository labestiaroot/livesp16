#include "edit/CommandBus.h"

#include "base/os/Time.h"
#include "edit/Commands.h"
#include "model/Project.h"

#include <algorithm>
#include <utility>

namespace edit
{
namespace
{
double monotonicMs() { return static_cast<double>(base::os::monotonicNs()) / 1.0e6; }
} // namespace

CommandBus::CommandBus(std::unique_ptr<model::Project> project)
    : project_(project ? std::move(project) : model::newProject()), clock_(monotonicMs),
      self_(std::make_shared<CommandBus*>(this))
{
}

CommandBus::~CommandBus() = default;

std::unique_ptr<model::Project> CommandBus::replaceProject(std::unique_ptr<model::Project> project)
{
    group_.reset();
    auto old = std::exchange(project_, project ? std::move(project) : model::newProject());
    ++generation_;
    ++revision_;
    history_.clear();
    history_.touch();
    history_.markClean();
    scratch_.clear();
    scratch_.add(StructuralChange {Structure::Project, base::Scope::project(), {}});
    publish(scratch_);
    chunks_ = {};
    return old;
}

std::unique_ptr<Command> CommandBus::run(Command& cmd)
{
    auto inverse = applyAndInvert(cmd, *project_);
    if (cmd.kind() == CommandKind::SetParam && ! static_cast<const SetParam&>(cmd).changed())
        return nullptr;
    ++revision_;
    scratch_.clear();
    cmd.collectChanges(scratch_);
    publish(scratch_);
    return inverse;
}

void CommandBus::publish(const ChangeSet& changes)
{
    if (changes.empty())
        return;
    if (hook_)
        hook_(changes, *project_);
    chunks_.merge(changes.dirty());
    batch_.merge(changes);
}

void CommandBus::record(std::unique_ptr<Command> inverse)
{
    if (! inverse)
        return;
    if (group_)
    {
        history_.clearRedo();
        group_->addOrMerge(std::move(inverse));
        history_.touch();
        return;
    }
    history_.pushOrMerge(std::move(inverse), clock_());
}

bool CommandBus::execute(std::unique_ptr<Command> cmd)
{
    if (! cmd || (guard_ && guard_(*cmd)))
        return false;
    record(run(*cmd));
    return true;
}

bool CommandBus::undo()
{
    closeGroup(); // undo ends an open pass, then undoes it as one step
    if (const auto* next = history_.nextUndo(); next != nullptr && guard_ && guard_(*next))
        return false;
    return history_.undo([this](Command& c) { return run(c); });
}

bool CommandBus::redo()
{
    closeGroup();
    if (const auto* next = history_.nextRedo(); next != nullptr && guard_ && guard_(*next))
        return false;
    return history_.redo([this](Command& c) { return run(c); });
}

std::string_view CommandBus::undoLabel() const noexcept
{
    return openGroupHasEdits() ? group_->label() : history_.undoLabel();
}

void CommandBus::beginGroup(std::string label)
{
    closeGroup();
    group_ = std::make_unique<CommandGroup>(std::move(label));
    groupStart_ = history_.state();
}

void CommandBus::endGroup() { closeGroup(); }

void CommandBus::closeGroup()
{
    if (! group_)
        return;
    auto done = std::move(group_);
    if (done->empty())
        return;
    done->reverse(); // recorded in execution order; the newest edit is undone first
    history_.push(std::move(done), groupStart_);
}

bool CommandBus::openGroupHasEdits() const noexcept { return group_ && ! group_->empty(); }

DirtyChunks CommandBus::takeDirtyChunks() noexcept { return std::exchange(chunks_, {}); }

void CommandBus::setClock(Clock clock) { clock_ = clock ? std::move(clock) : Clock(monotonicMs); }

Subscription CommandBus::subscribe(Observer observer)
{
    const auto id = nextObserver_++;
    observers_.push_back(std::make_unique<Entry>(Entry {id, std::move(observer)}));
    return Subscription(
        [weak = std::weak_ptr<CommandBus*>(self_), id]
        {
            if (auto alive = weak.lock())
                (*alive)->unsubscribe(id);
        });
}

void CommandBus::unsubscribe(std::uint64_t id)
{
    const auto it = std::find_if(observers_.begin(), observers_.end(), [id](const auto& o) { return o->id == id; });
    if (it == observers_.end())
        return;
    if (deliveringDepth_ > 0)
    {
        (*it)->live = false; // its function may be running right now
        needsCompact_ = true;
    }
    else
        observers_.erase(it);
}

void CommandBus::flush()
{
    if (batch_.empty() || deliveringDepth_ > 0)
        return;
    std::swap(delivering_, batch_);
    batch_.clear();
    delivering_.normalise();
    ++deliveringDepth_;
    const std::size_t n = observers_.size(); // added during delivery: the next batch
    for (std::size_t i = 0; i < n; ++i)
        if (observers_[i]->live)
            observers_[i]->fn(delivering_);
    if (--deliveringDepth_ == 0 && needsCompact_)
    {
        needsCompact_ = false;
        observers_.erase(std::remove_if(observers_.begin(), observers_.end(), [](const auto& o) { return ! o->live; }),
                         observers_.end());
    }
    delivering_.clear();
}
} // namespace edit
