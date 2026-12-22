// BL-06: SetProjectAfs (CommandBus) and assignProphet6Exclusive normalize afs.sendMode.
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

using domain::ChainAddress;
using domain::ChainTarget;

namespace
{
struct BusFixture
{
    double now = 0.0;
    edit::CommandBus bus;
    BusFixture()
    {
        bus.setClock([this] { return now; });
    }
};
} // namespace

TEST_CASE("BL-06: SetProjectAfs clamps and normalizes afs.sendMode via CommandBus", "[domain][bl06][afs]")
{
    BusFixture f;
    // Rack owner, Post route, incoming sendMode out of range -> 1.
    model::AfsSettings afs;
    afs.enabled = true;
    afs.targetKind = model::AfsTargetKind::Rack;
    afs.routeMode = model::AfsRouteMode::Post;
    afs.sendMode = 99;
    afs.targetRack = 2;
    afs.sendTrack = 5; // should be cleared for Rack
    REQUIRE(f.bus.execute(std::make_unique<edit::SetProjectAfs>(afs)));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(f.bus.project().settings.afs.sendTrack == -1);
    CHECK(f.bus.project().settings.afs.sendMode == 1);

    // Rack owner, Pre route, incoming sendMode 1 -> 0.
    afs.routeMode = model::AfsRouteMode::Pre;
    afs.sendMode = 1;
    REQUIRE(f.bus.execute(std::make_unique<edit::SetProjectAfs>(afs)));
    CHECK(f.bus.project().settings.afs.sendMode == 0);

    // Master owner: sendMode is only clamped (0..1), never normalized, whatever the route mode.
    model::AfsSettings m;
    m.enabled = true;
    m.targetKind = model::AfsTargetKind::Master;
    m.routeMode = model::AfsRouteMode::Master;
    m.sendMode = 1;
    REQUIRE(f.bus.execute(std::make_unique<edit::SetProjectAfs>(m)));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(f.bus.project().settings.afs.sendMode == 1);

    // Undo/Redo restores.
    REQUIRE(f.bus.undo());
    CHECK(f.bus.project().settings.afs.sendMode == 0);
    REQUIRE(f.bus.redo());
    CHECK(f.bus.project().settings.afs.sendMode == 1);

    // Track owner (sendTrack >= 0) with a Pre route: sendMode 1 -> 0.
    model::AfsSettings tr;
    tr.enabled = true;
    tr.targetKind = model::AfsTargetKind::Track;
    tr.routeMode = model::AfsRouteMode::Pre;
    tr.sendMode = 1;
    tr.sendTrack = 3;
    REQUIRE(f.bus.execute(std::make_unique<edit::SetProjectAfs>(tr)));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Track);
    CHECK(f.bus.project().settings.afs.sendTrack == 3);
    CHECK(f.bus.project().settings.afs.sendMode == 0);

    // Off route: the owner is kept, sendMode is only clamped (no Pre/Post normalization).
    model::AfsSettings off;
    off.enabled = true;
    off.targetKind = model::AfsTargetKind::Rack;
    off.routeMode = model::AfsRouteMode::Off;
    off.sendMode = 1;
    off.targetRack = 1;
    REQUIRE(f.bus.execute(std::make_unique<edit::SetProjectAfs>(off)));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(f.bus.project().settings.afs.routeMode == model::AfsRouteMode::Off);
    CHECK(f.bus.project().settings.afs.sendMode == 1);

    // Master owner with a Pre route and no send track: stays Master, sendMode preserved.
    model::AfsSettings mp;
    mp.enabled = true;
    mp.targetKind = model::AfsTargetKind::Master;
    mp.routeMode = model::AfsRouteMode::Pre;
    mp.sendMode = 1;
    mp.sendTrack = -1;
    REQUIRE(f.bus.execute(std::make_unique<edit::SetProjectAfs>(mp)));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(f.bus.project().settings.afs.sendMode == 1);
}

TEST_CASE("BL-06: assignProphet6Exclusive normalizes sendMode by route mode", "[domain][bl06][afs]")
{
    BusFixture f;
    // Rack, Pre -> sendMode 0.
    REQUIRE(domain::assignProphet6Exclusive(f.bus, 0, {ChainTarget::Rack, 4, 0}, model::AfsRouteMode::Pre));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(f.bus.project().settings.afs.routeMode == model::AfsRouteMode::Pre);
    CHECK(f.bus.project().settings.afs.sendMode == 0);

    // Track, Post -> sendMode 1.
    REQUIRE(domain::assignProphet6Exclusive(f.bus, 0, {ChainTarget::Track, 2, 0}, model::AfsRouteMode::Post));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Track);
    CHECK(f.bus.project().settings.afs.routeMode == model::AfsRouteMode::Post);
    CHECK(f.bus.project().settings.afs.sendMode == 1);
    CHECK(f.bus.project().settings.afs.sendTrack == 2);

    // Master: the assignment forces routeMode Master; a Master owner's sendMode is only clamped, so the previous
    // Track/Post mode survives.
    REQUIRE(domain::assignProphet6Exclusive(f.bus, 0, {ChainTarget::Master, 0, 0}));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(f.bus.project().settings.afs.routeMode == model::AfsRouteMode::Master);
    CHECK(f.bus.project().settings.afs.sendTrack == -1);
    CHECK(f.bus.project().settings.afs.sendMode == 1); // the previous Track/Post mode, clamped and kept

    // A Rack assignment with a non-Pre mode is Post, and its sendMode becomes 1.
    REQUIRE(domain::assignProphet6Exclusive(f.bus, 2, {ChainTarget::Rack, 5, 0}, model::AfsRouteMode::Off));
    CHECK(f.bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(f.bus.project().settings.afs.targetRack == 5);
    CHECK(f.bus.project().settings.afs.routeMode == model::AfsRouteMode::Post);
    CHECK(f.bus.project().settings.afs.sendMode == 1);
}