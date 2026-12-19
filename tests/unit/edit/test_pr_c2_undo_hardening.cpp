#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

using namespace edit;

TEST_CASE("SetProjectAfs: collectChanges emits Afs (BL-W5-04)", "[edit][undo][pr_c2]")
{
    model::AfsSettings afs;
    afs.enabled = true;
    afs.routeMode = model::AfsRouteMode::Post;
    afs.sendMode = 1;
    afs.sendTrack = 2;
    afs.targetKind = model::AfsTargetKind::Track;
    afs.targetRack = 3;

    SetProjectAfs cmd(afs, Coalesce::No);
    ChangeSet changes;
    cmd.collectChanges(changes);

    CHECK(changes.touches(Structure::Afs));
    CHECK_FALSE(changes.touches(Structure::Name));
    CHECK_FALSE(changes.touches(Structure::Effect));

    bool sawAfs = false;
    for (const auto& s : changes.structural())
    {
        if (s.kind == Structure::Afs)
        {
            sawAfs = true;
            CHECK(s.scope == base::Scope::project());
        }
    }
    CHECK(sawAfs);
}

TEST_CASE("SetParam: identical value produces zero undo entry (BL-W5-05)", "[edit][undo][pr_c2]")
{
    CommandBus bus;
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    const auto before = params::getRaw(bus.project(), params::ParamId::TrackVolume, scope);
    REQUIRE(before.has_value());

    CHECK_FALSE(bus.canUndo());
    const bool ok = bus.execute(SetParam::raw(params::ParamId::TrackVolume, scope, *before, Coalesce::No));
    CHECK(ok);
    CHECK_FALSE(bus.canUndo());
    CHECK(bus.history().undoLabel().empty());

    const bool ok2 = bus.execute(std::make_unique<SetParam>(params::ParamId::TrackVolume, scope, *before, Coalesce::No));
    CHECK(ok2);
    CHECK_FALSE(bus.canUndo());
}
