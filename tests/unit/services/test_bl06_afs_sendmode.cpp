// BL-06: sanitizeProject normalizes afs.sendMode against the project's AFS ownership.
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/store/ModelCodec.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

using namespace services::store;
using namespace services::interop::sp16;

namespace
{
model::AfsSettings makeAfs(model::AfsTargetKind kind, model::AfsRouteMode route, int sendMode, int sendTrack = -1)
{
    model::AfsSettings a;
    a.enabled = true;
    a.targetKind = kind;
    a.routeMode = route;
    a.sendMode = sendMode;
    a.sendTrack = sendTrack;
    if (kind == model::AfsTargetKind::Rack)
        a.targetRack = 2;
    else if (kind == model::AfsTargetKind::Track)
        a.targetRack = 1;
    return a;
}
} // namespace

TEST_CASE("BL-06: sanitizeProject normalizes afs.sendMode for Rack/Track owners, preserves Master/Off",
          "[services][bl06][afs]")
{
    // Rack owner: Pre -> 0, Post -> 1 regardless of incoming sendMode.
    for (int incoming : {-5, 0, 1, 7})
    {
        auto p = model::newProject();
        DecodeReport report;
        p->settings.afs = makeAfs(model::AfsTargetKind::Rack, model::AfsRouteMode::Pre, incoming);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 0);

        p = model::newProject();
        report = DecodeReport{};
        p->settings.afs = makeAfs(model::AfsTargetKind::Rack, model::AfsRouteMode::Post, incoming);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 1);
    }

    // Track owner (sendTrack >= 0): same normalization.
    for (int incoming : {-5, 0, 1, 7})
    {
        auto p = model::newProject();
        DecodeReport report;
        p->settings.afs = makeAfs(model::AfsTargetKind::Track, model::AfsRouteMode::Pre, incoming, 3);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 0);

        p = model::newProject();
        report = DecodeReport{};
        p->settings.afs = makeAfs(model::AfsTargetKind::Track, model::AfsRouteMode::Post, incoming, 3);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 1);
    }

    // Track-kind with sendTrack < 0 is not a non-Master owner: sendMode preserved (clamped only).
    {
        auto p = model::newProject();
        DecodeReport report;
        p->settings.afs = makeAfs(model::AfsTargetKind::Track, model::AfsRouteMode::Pre, 1, -1);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 1);
    }

    // Track-kind with sendTrack < 0 and Post route: not a non-Master owner either: preserved.
    {
        auto p = model::newProject();
        DecodeReport report;
        p->settings.afs = makeAfs(model::AfsTargetKind::Track, model::AfsRouteMode::Post, 0, -1);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 0);
    }

    // Master owner: sendMode preserved (clamped to 0..1), even when the route is Pre.
    for (int incoming : {0, 1})
    {
        auto p = model::newProject();
        DecodeReport report;
        p->settings.afs = makeAfs(model::AfsTargetKind::Master, model::AfsRouteMode::Master, incoming, -1);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == incoming);

        p = model::newProject();
        report = DecodeReport{};
        p->settings.afs = makeAfs(model::AfsTargetKind::Master, model::AfsRouteMode::Pre, incoming, 4);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == incoming);
    }

    // Off route: preserved whatever the owner kind (only Pre/Post normalize).
    for (const auto kind : {model::AfsTargetKind::Master, model::AfsTargetKind::Rack, model::AfsTargetKind::Track})
    {
        auto p = model::newProject();
        DecodeReport report;
        p->settings.afs = makeAfs(kind, model::AfsRouteMode::Off, 1, 3);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 1);
    }

    // Rack owner with a Master route: the route is left alone, the sendMode is preserved.
    {
        auto p = model::newProject();
        DecodeReport report;
        p->settings.afs = makeAfs(model::AfsTargetKind::Rack, model::AfsRouteMode::Master, 0);
        sanitizeProject(*p, report);
        CHECK(p->settings.afs.sendMode == 0);
    }
}

TEST_CASE("BL-06: sp16 Importer normalizes afs.sendMode for non-Master owners, idempotent on Master/Off",
          "[services][bl06][interop]")
{
    SECTION("Track owner + Pre route forces sendMode 0")
    {
        INTEROP_FIXTURE(g, "afs_track_pre");
        const auto bytes = interop_test::bytesOf(g.prj);
        auto im = importPrj(bytes);
        REQUIRE(im);
        const auto& afs = im.value().project->settings.afs;
        CHECK(afs.targetKind == model::AfsTargetKind::Track);
        CHECK(afs.routeMode == model::AfsRouteMode::Pre);
        CHECK(afs.sendTrack == 3);
        CHECK(afs.sendMode == 0);

        // The exported file carries the normalized mode: re-importing keeps it.
        auto ex = exportPrj(*im.value().project, bytes);
        REQUIRE(ex);
        auto again = importPrj(ex.value());
        REQUIRE(again);
        CHECK(again.value().project->settings.afs.routeMode == model::AfsRouteMode::Pre);
        CHECK(again.value().project->settings.afs.sendMode == 0);
        CHECK(again.value().project->settings.afs.sendTrack == 3);
    }

    SECTION("Track owner + Post route forces sendMode 1")
    {
        INTEROP_FIXTURE(g, "afs_track_post");
        auto im = importPrj(interop_test::bytesOf(g.prj));
        REQUIRE(im);
        const auto& afs = im.value().project->settings.afs;
        CHECK(afs.targetKind == model::AfsTargetKind::Track);
        CHECK(afs.routeMode == model::AfsRouteMode::Post);
        CHECK(afs.sendTrack == 2);
        CHECK(afs.sendMode == 1);
    }

    SECTION("Master owner preserves sendMode")
    {
        INTEROP_FIXTURE(g, "afs_master");
        auto im = importPrj(interop_test::bytesOf(g.prj));
        REQUIRE(im);
        const auto& afs = im.value().project->settings.afs;
        CHECK(afs.targetKind == model::AfsTargetKind::Master);
        CHECK(afs.routeMode == model::AfsRouteMode::Master);
        CHECK(afs.sendTrack == -1);
        CHECK(afs.sendMode == 1);
    }

    SECTION("Off route preserves sendMode")
    {
        INTEROP_FIXTURE(g, "afs_off");
        auto im = importPrj(interop_test::bytesOf(g.prj));
        REQUIRE(im);
        const auto& afs = im.value().project->settings.afs;
        CHECK(afs.routeMode == model::AfsRouteMode::Off);
        CHECK(afs.sendMode == 1);
    }
}