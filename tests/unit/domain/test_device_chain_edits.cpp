// Domain FxEdits for the unified 170-slot DeviceChain (6/4/4/6), SidechainSource, and Prophet-6 exclusivity (RED-01).
#include "domain/FxEdits.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <memory>

using domain::ChainAddress;
using domain::ChainTarget;

TEST_CASE(
    "domain FxEdits: insertDevice, removeDevice, moveDevice across Track(6)/Rack(4)/Send(4)/Master(6) with undo/redo",
    "[domain][fx][device-chain]")
{
    edit::CommandBus bus;
    const auto initial = std::make_unique<model::Project>(bus.project());

    struct ChainSpec
    {
        ChainTarget target;
        std::uint8_t busIdx;
        int capacity;
        model::EffectType a;
        model::EffectType b;
        model::EffectType c;
    };

    const ChainSpec specs[] = {
        {ChainTarget::Track, 3, base::kTrackChainMax, model::EffectType::MultiModeFilter, model::EffectType::Compressor,
         model::EffectType::Chorus},
        {ChainTarget::Rack, 7, base::kRackChainMax, model::EffectType::ParametricEq2, model::EffectType::InsertDelay,
         model::EffectType::Flanger},
        {ChainTarget::Send, 0, base::kSendChainMax, model::EffectType::SendDelay, model::EffectType::Reverb,
         model::EffectType::Chorus},
        {ChainTarget::Master, 0, base::kMasterChainMax, model::EffectType::Compressor, model::EffectType::Distortion,
         model::EffectType::ParametricEq2},
    };

    for (const auto& sp : specs)
    {
        INFO("target " << static_cast<int>(sp.target));
        const int cap = sp.capacity;

        // Fill capacity-1 slots at index 0, shifting prior entries right.
        REQUIRE(domain::insertDevice(bus, 1, {sp.target, sp.busIdx, 0}, sp.a));
        REQUIRE(domain::insertDevice(bus, 1, {sp.target, sp.busIdx, 0}, sp.b));
        CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 0}).type == sp.b);
        CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 1}).type == sp.a);

        // Fill remaining slots up to capacity.
        for (int i = 2; i < cap; ++i)
            REQUIRE(domain::insertDevice(bus, 1, {sp.target, sp.busIdx, static_cast<std::uint8_t>(i)}, sp.c));

        // Full chain refuses insertDevice without dropping the tail.
        const auto fullSnap = std::make_unique<model::Project>(bus.project());
        CHECK_FALSE(domain::insertDevice(bus, 1, {sp.target, sp.busIdx, 0}, sp.a));
        CHECK(bus.project() == *fullSnap);

        // Move tail (cap-1) to front (0) and verify bit-exact undo/redo.
        REQUIRE(domain::moveDevice(bus, 1, sp.target, sp.busIdx, cap - 1, 0));
        if (cap >= 3)
        {
            CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 0}).type == sp.c);
            CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 1}).type == sp.b);
            CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 2}).type == sp.a);
        }
        else
        {
            CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 0}).type == sp.a);
            CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 1}).type == sp.b);
        }

        // Move back from 0 to cap-1.
        REQUIRE(domain::moveDevice(bus, 1, sp.target, sp.busIdx, 0, cap - 1));
        CHECK(bus.project() == *fullSnap);

        // Remove slot 0, compacting trailing slots left and clearing tail.
        REQUIRE(domain::removeDevice(bus, 1, {sp.target, sp.busIdx, 0}));
        CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 0}).type == sp.a);
        CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, static_cast<std::uint8_t>(cap - 1)}).type ==
              model::EffectType::Off);

        // Undo everything back to `initial`.
        while (bus.canUndo())
            REQUIRE(bus.undo());
        CHECK(bus.project() == *initial);

        // Redo and undo one final remove step to verify bit-exact redo.
        while (bus.canRedo())
            REQUIRE(bus.redo());
        CHECK(domain::chainSlotOf(bus.project(), 1, {sp.target, sp.busIdx, 0}).type == sp.a);
        while (bus.canUndo())
            REQUIRE(bus.undo());
        CHECK(bus.project() == *initial);
    }

    // Boundary & invalid refusals.
    CHECK_FALSE(domain::insertDevice(bus, -1, {ChainTarget::Track, 0, 0}, model::EffectType::MultiModeFilter));
    CHECK_FALSE(
        domain::insertDevice(bus, base::kScenes, {ChainTarget::Track, 0, 0}, model::EffectType::MultiModeFilter));
    CHECK_FALSE(domain::insertDevice(bus, 0, {ChainTarget::Track, 0, base::kTrackChainMax},
                                     model::EffectType::MultiModeFilter));
    CHECK_FALSE(
        domain::insertDevice(bus, 0, {ChainTarget::Rack, 0, base::kRackChainMax}, model::EffectType::ParametricEq2));
    CHECK_FALSE(domain::insertDevice(bus, 0, {ChainTarget::Send, 0, base::kSendChainMax}, model::EffectType::Reverb));
    CHECK_FALSE(domain::insertDevice(bus, 0, {ChainTarget::Master, 0, base::kMasterChainMax},
                                     model::EffectType::ParametricEq2));
    CHECK_FALSE(domain::insertDevice(bus, 0, {ChainTarget::Track, 0, 0}, model::EffectType::Off));
    CHECK_FALSE(domain::insertDevice(bus, 0, {ChainTarget::Track, 0, 0}, model::EffectType::SendDelay));
    CHECK_FALSE(domain::moveDevice(bus, 0, ChainTarget::Track, 0, 1, 1));
    CHECK_FALSE(domain::moveDevice(bus, 0, ChainTarget::Rack, base::kRackBuses, 0, 1));
    CHECK_FALSE(domain::removeDevice(bus, 0, {ChainTarget::Master, 1, 0}));
}

TEST_CASE("domain FxEdits: setDeviceSidechain boundaries and Prophet-6 single-owner exclusivity (RED-01)",
          "[domain][fx][sidechain][afs]")
{
    edit::CommandBus bus;
    const auto initial = std::make_unique<model::Project>(bus.project());

    const ChainAddress t2{ChainTarget::Track, 2, 1};
    const model::SidechainSource validKey{model::BusKind::Track, 5, model::SidechainTap::PostFader};
    REQUIRE(domain::setDeviceSidechain(bus, 0, t2, validKey));
    CHECK(domain::chainSlotOf(bus.project(), 0, t2).sidechain == validKey);
    CHECK_FALSE(domain::setDeviceSidechain(bus, 0, t2, validKey)); // unchanged

    // Self-sidechain and out-of-range keys are refused.
    CHECK_FALSE(domain::setDeviceSidechain(bus, 0, t2, {model::BusKind::Track, 2, model::SidechainTap::PostFader}));
    CHECK_FALSE(domain::setDeviceSidechain(bus, 0, {ChainTarget::Rack, 4, 0},
                                           {model::BusKind::Rack, 4, model::SidechainTap::PreFader}));
    CHECK_FALSE(domain::setDeviceSidechain(bus, 0, {ChainTarget::Send, 0, 0},
                                           {model::BusKind::Send, 0, model::SidechainTap::PostFader}));
    CHECK_FALSE(domain::setDeviceSidechain(bus, 0, {ChainTarget::Master, 0, 0},
                                           {model::BusKind::Master, 0, model::SidechainTap::PostFader}));
    CHECK_FALSE(
        domain::setDeviceSidechain(bus, 0, t2, {model::BusKind::Track, base::kTracks, model::SidechainTap::PostFader}));
    CHECK_FALSE(domain::setDeviceSidechain(bus, 0, t2,
                                           {model::BusKind::Rack, base::kRackBuses, model::SidechainTap::PostFader}));

    REQUIRE(bus.undo());
    CHECK(bus.project() == *initial);
    REQUIRE(bus.redo());
    CHECK(domain::chainSlotOf(bus.project(), 0, t2).sidechain == validKey);
    REQUIRE(bus.undo());

    // Prophet-6 single-owner exclusivity across Master, Rack, and Track (RED-01).
    CHECK_FALSE(domain::prophet6Owner(bus.project(), 0).has_value());
    CHECK_FALSE(domain::assignProphet6Exclusive(bus, 0, {ChainTarget::Send, 0, 0})); // Send cannot own AFS

    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {ChainTarget::Rack, 5, 0}, model::AfsRouteMode::Pre));
    REQUIRE(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Rack, 5, 0});
    CHECK(bus.project().settings.afs.enabled);
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(bus.project().settings.afs.targetRack == 5);
    CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Pre);
    CHECK(bus.project().settings.afs.sendTrack == -1);

    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {ChainTarget::Track, 3, 2}, model::AfsRouteMode::Pre));
    REQUIRE(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Track, 3, 0});
    CHECK(bus.project().settings.afs.enabled);
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Track);
    CHECK(bus.project().settings.afs.targetRack == 0);
    CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Pre);
    CHECK(bus.project().settings.afs.sendTrack == 3);
    CHECK_FALSE(domain::assignProphet6Exclusive(bus, 0, {ChainTarget::Track, 3, 0}, model::AfsRouteMode::Pre));

    // Re-assigning to Track 9 detaches Track 3 atomically.
    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {ChainTarget::Track, 9, 0}, model::AfsRouteMode::Post));
    REQUIRE(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Track, 9, 0});
    CHECK(bus.project().settings.afs.sendTrack == 9);
    CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Post);

    // Assigning to Master detaches Track 9 atomically.
    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {ChainTarget::Master, 0, 0}));
    REQUIRE(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Master, 0, 0});
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Master);
    CHECK(bus.project().settings.afs.sendTrack == -1);

    // Clear and undo/redo restores each prior owner bit-exactly.
    REQUIRE(domain::clearProphet6(bus, 0));
    CHECK_FALSE(domain::prophet6Owner(bus.project(), 0).has_value());
    CHECK_FALSE(domain::clearProphet6(bus, 0));

    REQUIRE(bus.undo());
    CHECK(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Master, 0, 0});
    REQUIRE(bus.undo());
    CHECK(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Track, 9, 0});
    REQUIRE(bus.undo());
    CHECK(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Track, 3, 0});
    REQUIRE(bus.undo());
    CHECK(domain::prophet6Owner(bus.project(), 0) == ChainAddress{ChainTarget::Rack, 5, 0});
    REQUIRE(bus.undo());
    CHECK(bus.project() == *initial);
}

TEST_CASE("P1-1 (WF-MR-11): 64-Track-FX chain cap allows 64 active chains and cleanly rejects the 65th",
          "[domain][fx][multirack][p1-1][wf-mr-11]")
{
    edit::CommandBus bus;
    // Activate 128 (scene, track) chains across Racks 0..7 (16 tracks each).
    for (int r = 0; r < 8; ++r)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            std::string err;
            REQUIRE(domain::selectChainFxType(bus, r, {ChainTarget::Track, static_cast<std::uint8_t>(t), 0},
                                              model::EffectType::Chorus, &err));
            CHECK(err.empty());
        }
    }
    REQUIRE(domain::activeTrackFxChainCount(bus.project()) == base::kMaxActiveTrackChains);
    REQUIRE_FALSE(domain::canActivateTrackFxChain(bus.project(), 8, 0));
    REQUIRE(domain::canActivateTrackFxChain(bus.project(), 0, 0));

    // Adding a second device on an already-active chain (0, 0) succeeds.
    {
        std::string err;
        REQUIRE(domain::insertDevice(bus, 0, {ChainTarget::Track, 0, 1}, model::EffectType::Distortion, &err));
        CHECK(err.empty());
    }

    // Attempting a 129th Track FX chain via all 4 entrypoints fails cleanly with errorOut and zero model mutation.
    const auto snapFull = std::make_unique<model::Project>(bus.project());
    {
        std::string err;
        CHECK_FALSE(domain::insertDevice(bus, 8, {ChainTarget::Track, 0, 0}, model::EffectType::Chorus, &err));
        CHECK_FALSE(err.empty());
        CHECK(bus.project() == *snapFull);
    }
    {
        std::string err;
        CHECK_FALSE(domain::selectChainFxType(bus, 8, {ChainTarget::Track, 0, 0}, model::EffectType::Chorus, &err));
        CHECK_FALSE(err.empty());
        CHECK(bus.project() == *snapFull);
    }
    {
        std::string err;
        CHECK_FALSE(domain::selectFxType(bus, 0, 8, 0, model::EffectType::Chorus, &err));
        CHECK_FALSE(err.empty());
        CHECK(bus.project() == *snapFull);
    }
    {
        std::string err;
        CHECK_FALSE(domain::selectFxPlugin(bus, 0, 8, 0, "test.stereo", "Stereo", "/tmp/fx.clap", &err));
        CHECK_FALSE(err.empty());
        CHECK(bus.project() == *snapFull);
    }
}

TEST_CASE("P1-2 (WF-MR-12): Cross-rack transitive Sidechain cycle rejection & Send B -> Master -> Track cycle",
          "[domain][fx][sidechain][multirack][p1-2][wf-mr-12]")
{
    edit::CommandBus bus;

    // 1. Cross-rack Track <-> Track cycle: Rack 0 Track 0 <- Rack 1 Track 0, then Rack 1 Track 0 <- Rack 0 Track 0.
    const ChainAddress r0t0{ChainTarget::Track, 0, 0};
    const ChainAddress r1t0{ChainTarget::Track, 0, 0};
    {
        std::string err;
        REQUIRE(domain::setDeviceSidechain(bus, 0, r0t0, {model::BusKind::Track, 0, model::SidechainTap::PostFader, 1},
                                           &err));
        CHECK(err.empty());
    }
    const auto snap1 = std::make_unique<model::Project>(bus.project());
    {
        std::string err;
        CHECK_FALSE(domain::setDeviceSidechain(bus, 1, r1t0,
                                               {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0}, &err));
        CHECK_FALSE(err.empty());
        CHECK(bus.project() == *snap1);
    }

    // 2. Transitive cycle through global Send B and Master:
    //    Send B <- Rack 2 Track 3 (Send B keyed by (2, 3));
    //    Master <- Send B (already implicit when fxMode != Master, also test explicit);
    //    Rack 2 Track 3 <- Master -> must be rejected with errorOut!
    const ChainAddress sendB{ChainTarget::Send, 1, 0};
    const ChainAddress master{ChainTarget::Master, 0, 0};
    const ChainAddress r2t3{ChainTarget::Track, 3, 0};
    REQUIRE(domain::setDeviceSidechain(bus, 0, sendB, {model::BusKind::Track, 3, model::SidechainTap::PostFader, 2}));
    REQUIRE(domain::setDeviceSidechain(bus, 0, master, {model::BusKind::Send, 1, model::SidechainTap::PostFader, -1}));

    const auto snap2 = std::make_unique<model::Project>(bus.project());
    {
        std::string err;
        CHECK(domain::wouldCreateSidechainCycle(bus.project(), 2, r2t3,
                                                {model::BusKind::Master, 0, model::SidechainTap::PostFader, -1}));
        CHECK_FALSE(domain::setDeviceSidechain(bus, 2, r2t3,
                                               {model::BusKind::Master, 0, model::SidechainTap::PostFader, -1}, &err));
        CHECK_FALSE(err.empty());
        CHECK(bus.project() == *snap2);
    }

    // Valid acyclic cross-rack tap (Rack 1 Track 2 -> Rack 0 Track 1) is accepted cleanly.
    {
        std::string err;
        REQUIRE(domain::setDeviceSidechain(bus, 0, {ChainTarget::Track, 1, 0},
                                           {model::BusKind::Track, 2, model::SidechainTap::PostFader, 1}, &err));
        CHECK(err.empty());
    }
}

TEST_CASE("domain FxEdits: selectChainFxPlugin across Track/Rack/Send/Master, 64-chain cap & undo/redo",
          "[domain][fx][plugin][bug-11]")
{
    edit::CommandBus bus;

    const std::array<ChainAddress, 4> targets = {
        ChainAddress{ChainTarget::Track, 3, 2},
        ChainAddress{ChainTarget::Rack, 1, 1},
        ChainAddress{ChainTarget::Send, 1, 0},
        ChainAddress{ChainTarget::Master, 0, 1},
    };

    for (const auto& addr : targets)
    {
        const int scene = addr.target == ChainTarget::Rack ? static_cast<int>(addr.busIndex) : 0;
        std::string err;
        REQUIRE(domain::selectChainFxPlugin(bus, scene, addr, "test.stereo", "Stereo gain", "/tmp/fx.clap", &err));
        CHECK(err.empty());
        const auto& slot = domain::chainSlotOf(bus.project(), scene, addr);
        CHECK(slot.type == model::EffectType::Plugin);
        CHECK(slot.plugin.id == "test.stereo");
        CHECK(slot.plugin.name == "Stereo gain");
        CHECK(slot.plugin.path == "/tmp/fx.clap");

        // Same plugin id is a clean no-op.
        CHECK_FALSE(domain::selectChainFxPlugin(bus, scene, addr, "test.stereo", "Stereo gain", "/tmp/fx.clap", &err));

        // Empty id clears to Off, and undo restores the plugin slot.
        REQUIRE(domain::selectChainFxPlugin(bus, scene, addr, "", "", "", &err));
        CHECK(domain::chainSlotOf(bus.project(), scene, addr).type == model::EffectType::Off);
        REQUIRE(bus.undo());
        CHECK(domain::chainSlotOf(bus.project(), scene, addr).type == model::EffectType::Plugin);
        CHECK(domain::chainSlotOf(bus.project(), scene, addr).plugin.id == "test.stereo");
    }

    // Invalid scene or chain address is rejected cleanly without mutating the project.
    const auto snap = std::make_unique<model::Project>(bus.project());
    CHECK_FALSE(domain::selectChainFxPlugin(bus, -1, {ChainTarget::Track, 0, 0}, "test.mono", "Mono", "/tmp/m.clap"));
    CHECK_FALSE(domain::selectChainFxPlugin(bus, base::kScenes, {ChainTarget::Track, 0, 0}, "test.mono", "Mono",
                                            "/tmp/m.clap"));
    CHECK_FALSE(domain::selectChainFxPlugin(bus, 0, {ChainTarget::Track, 0, base::kTrackChainMax}, "test.mono", "Mono",
                                            "/tmp/m.clap"));
    CHECK(bus.project() == *snap);

    // 128-track FX chain cap enforcement on selectChainFxPlugin.
    edit::CommandBus capBus;
    for (int r = 0; r < 8; ++r)
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(domain::selectChainFxPlugin(capBus, r, {ChainTarget::Track, static_cast<std::uint8_t>(t), 0},
                                                "test.stereo", "Stereo", "/tmp/fx.clap"));
    std::string capErr;
    CHECK_FALSE(domain::selectChainFxPlugin(capBus, 8, {ChainTarget::Track, 0, 0}, "test.stereo", "Stereo",
                                            "/tmp/fx.clap", &capErr));
    CHECK_FALSE(capErr.empty());
}
