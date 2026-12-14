// PR-E1E-3 UndoStack accounting: sizeBytes measures actual size (not capacity),
// evicted() counts cap drops and persists across clear().
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/DeepSize.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <memory>
#include <string>

namespace
{
struct ClockBus
{
    double now = 0.0;
    edit::CommandBus bus;
    ClockBus() { bus.setClock([this] { return now; }); }
};

base::Scope atTrack(int s, int t)
{
    return base::Scope::ofTrack(base::SceneIndex{s}, base::TrackIndex{t});
}
} // namespace

TEST_CASE("pr-e1e3 undostack: sizeBytes reflects size not capacity", "[pr-e1e3][edit]")
{
    model::RackBus b;
    b.name.reserve(static_cast<std::size_t>(8192));
    b.name = "hi";
    CHECK(b.name.size() == static_cast<std::size_t>(2));
    CHECK(b.name.capacity() >= static_cast<std::size_t>(8192));
    CHECK(edit::heapBytes(b.name) == static_cast<std::size_t>(3));

    auto cmd = std::make_unique<edit::SetRackBus>(2, b, edit::Coalesce::No);
    const std::size_t expected = sizeof(edit::SetRackBus) + edit::heapBytes(cmd->value());
    CHECK(cmd->sizeBytes() == expected);
    CHECK(cmd->sizeBytes() < sizeof(edit::SetRackBus) + static_cast<std::size_t>(64));

    ClockBus f;
    REQUIRE(f.bus.execute(std::make_unique<edit::SetRackBus>(2, b, edit::Coalesce::No)));
    CHECK(f.bus.history().bytes() == sizeof(edit::SetRackBus));

    auto track = std::make_unique<model::Track>();
    track->name.reserve(static_cast<std::size_t>(4096));
    track->name = "abc";
    CHECK(track->name.size() == static_cast<std::size_t>(3));
    const std::size_t trackHeap = edit::heapBytes(*track);
    CHECK(trackHeap == edit::deepSize(*track) - sizeof(model::Track));
    CHECK(trackHeap < static_cast<std::size_t>(64));
    auto ex = edit::makeExchange("LOAD TRACK", edit::trackSlot(base::SceneIndex{4}, base::TrackIndex{9}),
                                 std::move(track));
    CHECK(ex->sizeBytes() < sizeof(model::Track) + 4096);
}

TEST_CASE("pr-e1e3 undostack: evicted increments on cap and persists across clear", "[pr-e1e3][edit]")
{
    ClockBus f;
    f.bus.history().setCapBytes(4 * sizeof(edit::SetParam));
    for (int t = 0; t < 10; ++t)
    {
        f.bus.execute(
            std::make_unique<edit::SetParam>(params::ParamId::TrackVolume, atTrack(0, t), 1.0, edit::Coalesce::No));
        f.now += 2000.0;
    }
    CHECK(f.bus.history().undoDepth() == static_cast<std::size_t>(4));
    const std::uint64_t evicted = f.bus.history().evicted();
    CHECK(evicted == static_cast<std::uint64_t>(6));
    CHECK(f.bus.history().bytes() <= f.bus.history().capBytes());

    f.bus.history().clear();
    CHECK(f.bus.history().undoDepth() == static_cast<std::size_t>(0));
    CHECK(f.bus.history().redoDepth() == static_cast<std::size_t>(0));
    CHECK(f.bus.history().bytes() == static_cast<std::size_t>(0));
    CHECK(f.bus.history().evicted() == evicted);
}

TEST_CASE("pr-e1e3 undostack: a group charges its live children, not the vector's spare slots", "[pr-e1e3][edit]")
{
    ClockBus f;
    CHECK(f.bus.history().bytes() == std::size_t{0});
    f.bus.execute(
        std::make_unique<edit::SetParam>(params::ParamId::TrackVolume, atTrack(0, 0), 10.0, edit::Coalesce::No));
    CHECK(f.bus.history().bytes() == sizeof(edit::SetParam)); // one knob: exactly its inverse's size

    const std::size_t before = f.bus.history().bytes();
    f.bus.beginGroup("PR E1E3"); // short label: inside the small-string buffer, heapBytes 0
    f.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackPan, atTrack(1, 0), 5.0, edit::Coalesce::No));
    f.bus.execute(
        std::make_unique<edit::SetParam>(params::ParamId::TrackVolume, atTrack(1, 1), 5.0, edit::Coalesce::No));
    f.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackPan, atTrack(1, 2), 5.0, edit::Coalesce::No));
    f.bus.endGroup();
    // Three distinct targets inside the group: three inverse children the stack stores for real — the
    // accounting is the group plus exactly three child slots (children_.size(), never capacity()).
    CHECK(f.bus.history().bytes() - before ==
          sizeof(edit::CommandGroup) + 3 * sizeof(std::unique_ptr<edit::Command>) + 3 * sizeof(edit::SetParam));
    CHECK(f.bus.history().undoDepth() == static_cast<std::size_t>(2)); // the knob and the group: two steps
}
