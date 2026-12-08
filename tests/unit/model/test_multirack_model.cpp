// Unified 16-Rack Model v5 contracts (MR-01.1, MR-01.2, MR-01.3, CTRL-MR-02, M-MR-03 killer):
// - Unified 16-Rack hierarchy (scenes[r].bus == rackBus(r), absence of Scene::rackBuses / Track::rackBus)
// - OOB index clamping on Project::rack(r), Project::rackBus(r), sendChainSlot, masterChainSlot, RackBus::chainSlot
// - Project-global sendFx + extraSendFx (4), masterFx + extraMasterFx (6), routing, tempo, AfsSettings
// - EnvTime and dsp::GainLaw immunity against NaN, +-Inf, negatives, and OOB (> 127)
// - Project::effectivePattern(r, t) across Global / Scene(Rack) / Track with divergence (M-MR-03 killer)
// - Section::rackMask and Track::chokeGroup / SidechainSource bounds
#include "base/Limits.h"
#include "dsp/GainLaw.h"
#include "model/EnvTime.h"
#include "model/PluginStates.h"
#include "model/Project.h"
#include "model/Reflect.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>

namespace
{
template <typename S>
concept HasRackBusesMember = requires(const S& s) { s.rackBuses; };

template <typename T>
concept HasTrackRackBusMember = requires(const T& t) { t.rackBus; };

template <typename S>
concept HasSingleBusMember = requires(const S& s) { s.bus; };
} // namespace

TEST_CASE("multirack model: Unified 16-Rack hierarchy invariants, absence of v4 nesting, and OOB clamping",
          "[model][multirack][mr-01.1]")
{
    STATIC_REQUIRE(base::kRacks == base::kScenes);
    STATIC_REQUIRE(base::kRackBuses == base::kRacks);
    STATIC_REQUIRE(base::kSendChainMax == 4);
    STATIC_REQUIRE(base::kMasterChainMax == 6);
    STATIC_REQUIRE(base::kRackChainMax == 4);
    STATIC_REQUIRE(base::kTrackChainMax == 6);
    STATIC_REQUIRE(base::kMaxActiveTrackChains == 64);

    STATIC_REQUIRE(std::is_same_v<model::Rack, model::Scene>);
    STATIC_REQUIRE(std::is_same_v<model::ProjectRouting, model::SceneRouting>);
    STATIC_REQUIRE(! HasRackBusesMember<model::Scene>);
    STATIC_REQUIRE(! HasTrackRackBusMember<model::Track>);
    STATIC_REQUIRE(HasSingleBusMember<model::Scene>);
    STATIC_REQUIRE(sizeof(model::Project::scenes) == static_cast<std::size_t>(base::kRacks) * sizeof(model::Scene));
    STATIC_REQUIRE(sizeof(model::Scene::bus) == sizeof(model::RackBus));
    STATIC_REQUIRE(static_cast<std::uint8_t>(model::LaunchMode::Layered) == 0);
    STATIC_REQUIRE(static_cast<std::uint8_t>(model::LaunchMode::Exclusive) == 1);

    auto proj = model::newProject();
    const model::Project& cproj = *proj;

    for (int r = 0; r < base::kRacks; ++r)
    {
        CHECK(&proj->rack(r) == &proj->scenes[static_cast<std::size_t>(r)]);
        CHECK(&cproj.rack(r) == &cproj.scenes[static_cast<std::size_t>(r)]);
        CHECK(&proj->rackBus(r) == &proj->scenes[static_cast<std::size_t>(r)].bus);
        CHECK(&cproj.rackBus(r) == &cproj.scenes[static_cast<std::size_t>(r)].bus);
        CHECK(proj->rackBus(r).launchMode == model::LaunchMode::Layered);
        CHECK(proj->rackBus(r).volume == 100);
        CHECK_FALSE(proj->rackBus(r).mute);
    }

    // OOB clamping for rack() and rackBus() on negative and >= 16 indices
    for (const int low : {-1, -128, std::numeric_limits<int>::min()})
    {
        CHECK(&proj->rack(low) == &proj->scenes[0]);
        CHECK(&cproj.rack(low) == &cproj.scenes[0]);
        CHECK(&proj->rackBus(low) == &proj->scenes[0].bus);
        CHECK(&cproj.rackBus(low) == &cproj.scenes[0].bus);
    }
    for (const int high : {base::kRacks, 255, 65536, std::numeric_limits<int>::max()})
    {
        CHECK(&proj->rack(high) == &proj->scenes[base::kRacks - 1]);
        CHECK(&cproj.rack(high) == &cproj.scenes[base::kRacks - 1]);
        CHECK(&proj->rackBus(high) == &proj->scenes[base::kRacks - 1].bus);
        CHECK(&cproj.rackBus(high) == &cproj.scenes[base::kRacks - 1].bus);
    }

    // RackBus::chainSlot clamping
    auto& bus0 = proj->rackBus(0);
    CHECK(model::RackBus::chainSlotCount() == base::kRackChainMax);
    CHECK(&bus0.chainSlot(-1) == &bus0.deviceChain[0]);
    CHECK(&bus0.chainSlot(0) == &bus0.deviceChain[0]);
    CHECK(&bus0.chainSlot(base::kRackChainMax) == &bus0.deviceChain[base::kRackChainMax - 1]);
    CHECK(&bus0.chainSlot(255) == &bus0.deviceChain[base::kRackChainMax - 1]);

    // LaunchMode toggle mutates only target RackBus without aliasing adjacent Racks
    proj->rackBus(3).launchMode = model::LaunchMode::Exclusive;
    proj->rackBus(3).volume = 80;
    CHECK(proj->rackBus(2).launchMode == model::LaunchMode::Layered);
    CHECK(proj->rackBus(2).volume == 100);
    CHECK(proj->rackBus(4).launchMode == model::LaunchMode::Layered);
    CHECK(proj->rackBus(4).volume == 100);
}

TEST_CASE("multirack model: Project-global Send/Master chains, routing, tempo, and AfsSettings targets",
          "[model][multirack][mr-01.2]")
{
    STATIC_REQUIRE(model::Project::sendChainCount() == base::kSendChainMax);
    STATIC_REQUIRE(model::Project::masterChainCount() == base::kMasterChainMax);
    STATIC_REQUIRE(static_cast<std::uint8_t>(model::AfsTargetKind::Master) == 0);
    STATIC_REQUIRE(static_cast<std::uint8_t>(model::AfsTargetKind::Rack) == 1);
    STATIC_REQUIRE(static_cast<std::uint8_t>(model::AfsTargetKind::Track) == 2);

    auto proj = model::newProject();
    const model::Project& cproj = *proj;

    CHECK(proj->settings.tempo == 120.0);
    CHECK(proj->routing == model::ProjectRouting {});
    CHECK(proj->settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(proj->settings.afs.targetRack == 0);
    CHECK(proj->settings.afs.sendTrack == -1);

    // Send chain (1 + 3 = 4 slots) and OOB clamping
    CHECK(&proj->sendChainSlot(-1) == &proj->sendFx);
    CHECK(&proj->sendChainSlot(0) == &proj->sendFx);
    CHECK(&cproj.sendChainSlot(0) == &cproj.sendFx);
    for (int i = 1; i < base::kSendChainMax; ++i)
    {
        CHECK(&proj->sendChainSlot(i) == &proj->extraSendFx[static_cast<std::size_t>(i - 1)]);
        CHECK(&cproj.sendChainSlot(i) == &cproj.extraSendFx[static_cast<std::size_t>(i - 1)]);
    }
    CHECK(&proj->sendChainSlot(base::kSendChainMax) == &proj->extraSendFx[base::kExtraSendSlots - 1]);
    CHECK(&proj->sendChainSlot(99) == &proj->extraSendFx[base::kExtraSendSlots - 1]);

    // Master chain (1 + 5 = 6 slots) and OOB clamping
    CHECK(&proj->masterChainSlot(-1) == &proj->masterFx);
    CHECK(&proj->masterChainSlot(0) == &proj->masterFx);
    CHECK(&cproj.masterChainSlot(0) == &cproj.masterFx);
    for (int i = 1; i < base::kMasterChainMax; ++i)
    {
        CHECK(&proj->masterChainSlot(i) == &proj->extraMasterFx[static_cast<std::size_t>(i - 1)]);
        CHECK(&cproj.masterChainSlot(i) == &cproj.extraMasterFx[static_cast<std::size_t>(i - 1)]);
    }
    CHECK(&proj->masterChainSlot(base::kMasterChainMax) == &proj->extraMasterFx[base::kExtraMasterSlots - 1]);
    CHECK(&proj->masterChainSlot(99) == &proj->extraMasterFx[base::kExtraMasterSlots - 1]);

    // AfsSettings across Master, Rack (0..15), and Track
    proj->settings.afs = {true, model::AfsRouteMode::Pre, 0, -1, model::AfsTargetKind::Rack, 15, {}};
    CHECK(proj->settings.afs.enabled);
    CHECK(proj->settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(proj->settings.afs.targetRack == base::kRacks - 1);
}

TEST_CASE("multirack model: EnvTime and dsp::GainLaw reject NaN, +-Inf, negatives, and OOB deterministically",
          "[model][multirack][fuzz][ctrl-mr-02]")
{
    const double qnanD = std::numeric_limits<double>::quiet_NaN();
    const double negNanD = -std::numeric_limits<double>::quiet_NaN();
    const double pinfD = std::numeric_limits<double>::infinity();
    const double ninfD = -std::numeric_limits<double>::infinity();

    const float qnanF = std::numeric_limits<float>::quiet_NaN();
    const float negNanF = -std::numeric_limits<float>::quiet_NaN();
    const float pinfF = std::numeric_limits<float>::infinity();
    const float ninfF = -std::numeric_limits<float>::infinity();

    // dsp::GainLaw int OOB clamping
    CHECK(dsp::GainLaw::clampIndex(-1) == 0);
    CHECK(dsp::GainLaw::clampIndex(std::numeric_limits<int>::min()) == 0);
    CHECK(dsp::GainLaw::clampIndex(128) == 127);
    CHECK(dsp::GainLaw::clampIndex(std::numeric_limits<int>::max()) == 127);
    CHECK(dsp::GainLaw::gain(-5) == 0.0f);
    CHECK(dsp::GainLaw::gain(100) == 1.0f);
    CHECK(dsp::GainLaw::gain(255) == dsp::GainLaw::gain(127));

    // dsp::GainLaw floating-point NaN / +-Inf / OOB clamping (double and float):
    // all non-finite inputs (NaN, -Inf, +Inf) fail-closed to index 0 / silent gain 0.0f / -Inf dB,
    // while finite values >= 127 clamp to 127.
    for (const double bad : {qnanD, negNanD, ninfD, pinfD, -1.0, -100.5, 0.0})
    {
        CHECK(dsp::GainLaw::clampIndex(bad) == 0);
        const float g = dsp::GainLaw::gain(bad);
        CHECK(std::isfinite(g));
        CHECK(g == 0.0f);
        CHECK(dsp::GainLaw::gainExact(bad) == 0.0);
    }
    for (const double hi : {127.0, 128.0, 9999.0})
    {
        CHECK(dsp::GainLaw::clampIndex(hi) == 127);
        const float g = dsp::GainLaw::gain(hi);
        CHECK(std::isfinite(g));
        CHECK(g == dsp::GainLaw::gain(127));
    }
    for (const float bad : {qnanF, negNanF, ninfF, pinfF, -10.0f, 0.0f})
    {
        CHECK(dsp::GainLaw::clampIndex(bad) == 0);
        const float g = dsp::GainLaw::gain(bad);
        CHECK(std::isfinite(g));
        CHECK(g == 0.0f);
    }
    for (const float hi : {127.0f, 128.0f, 1e20f})
    {
        CHECK(dsp::GainLaw::clampIndex(hi) == 127);
        const float g = dsp::GainLaw::gain(hi);
        CHECK(std::isfinite(g));
        CHECK(g == dsp::GainLaw::gain(127));
    }
    CHECK(dsp::GainLaw::decibels(qnanD) == -std::numeric_limits<double>::infinity());
    CHECK(dsp::GainLaw::decibels(pinfD) == -std::numeric_limits<double>::infinity());
    CHECK(std::isfinite(dsp::GainLaw::decibels(9999.0)));
    CHECK(dsp::GainLaw::decibels(9999.0) == Catch::Approx(dsp::GainLaw::decibels(127)));

    // EnvTime against NaN, +-Inf, negatives, and > 127
    using model::ampenv::EnvStage;
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, qnanF) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, negNanF) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, ninfF) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, -50.0f) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, 128.0f) == 127);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, pinfF) == 127);

    CHECK(model::ampenv::clampIndex(EnvStage::Hold, qnanF) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Hold, ninfF) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Hold, -1.0f) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Hold, 128.0f) == 128);
    CHECK(model::ampenv::clampIndex(EnvStage::Hold, pinfF) == 128);

    CHECK(model::ampenv::indexFromStored(EnvStage::Attack, qnanD) == 0);
    CHECK(model::ampenv::indexFromStored(EnvStage::Attack, ninfD) == 0);
    CHECK(model::ampenv::indexFromStored(EnvStage::Attack, -0.5) == 0);
    CHECK(model::ampenv::indexFromStored(EnvStage::Attack, 1.5) == 127);
    CHECK(model::ampenv::indexFromStored(EnvStage::Attack, pinfD) == 127);

    CHECK(model::ampenv::indexFromStored(EnvStage::Release, qnanD) == 0);
    CHECK(model::ampenv::indexFromStored(EnvStage::Release, ninfD) == 0);
    CHECK(model::ampenv::indexFromStored(EnvStage::Release, 1.0) == 128);
    CHECK(model::ampenv::indexFromStored(EnvStage::Release, pinfD) == 128);

    // envSecondsExact / envSeconds with NaN / +-Inf / OOB bpm while sync=true
    for (const double badBpm : {qnanD, ninfD, pinfD, -120.0, 0.0, 9999.0})
    {
        const double sExact = model::ampenv::envSecondsExact(EnvStage::Attack, 60, true, badBpm);
        const float sFloat = model::ampenv::envSeconds(EnvStage::Attack, 60, true, badBpm);
        CHECK(std::isfinite(sExact));
        CHECK(sExact > 0.0);
        CHECK(std::isfinite(sFloat));
        CHECK(sFloat > 0.0f);
    }
}

TEST_CASE("multirack model: Project::effectivePattern kills M-MR-03 across diverging Global/Rack/Track patterns",
          "[model][multirack][m-mr-03]")
{
    auto proj = model::newProject();
    proj->settings.currentScene = 4; // simulate editScene != 0
    proj->settings.currentPattern = 11;

    for (int r = 0; r < base::kRacks; ++r)
    {
        auto& rack = proj->rack(r);
        rack.scenePattern = static_cast<std::uint8_t>((r + 2) % base::kPatterns); // diverges from currentPattern (11)
        for (int t = 0; t < base::kTracks; ++t)
            rack.trackPatterns[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>((r + t + 5) % base::kPatterns);
    }
    // Force scenes[currentScene].scenePattern != currentPattern specifically for M-MR-03
    proj->rack(proj->settings.currentScene).scenePattern = 3;
    REQUIRE(proj->rack(proj->settings.currentScene).scenePattern != proj->settings.currentPattern);

    proj->settings.patternScope = model::PatternScope::Global;
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(proj->effectivePattern(r, t) == 11);

    proj->settings.patternScope = model::PatternScope::Scene;
    for (int r = 0; r < base::kRacks; ++r)
    {
        const int expected = (r == 4) ? 3 : ((r + 2) % base::kPatterns);
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(proj->effectivePattern(r, t) == expected);
    }

    proj->settings.patternScope = model::PatternScope::Track;
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(proj->effectivePattern(r, t) == (r + t + 5) % base::kPatterns);
}

TEST_CASE("multirack model: Section::rackMask, Track::chokeGroup, and SidechainSource bounds",
          "[model][multirack][mr-01.3]")
{
    model::Section sec;
    CHECK(sec.rackMask == 0u);
    sec.rackMask = 0x8005u; // Racks 0, 2, 15
    CHECK((sec.rackMask & (std::uint16_t {1} << 0)) != 0);
    CHECK((sec.rackMask & (std::uint16_t {1} << 2)) != 0);
    CHECK((sec.rackMask & (std::uint16_t {1} << 15)) != 0);
    CHECK((sec.rackMask & (std::uint16_t {1} << 1)) == 0);

    model::Track tr;
    CHECK(tr.chokeGroup == 0);
    for (int g = 0; g <= 8; ++g)
    {
        tr.chokeGroup = g;
        CHECK(tr.chokeGroup == g);
    }

    const model::SidechainSource oobTrack {model::BusKind::Track, 200, model::SidechainTap::PostFader};
    CHECK(oobTrack.clamped().index == static_cast<std::uint8_t>(base::kTracks - 1));

    const model::SidechainSource oobRack {model::BusKind::Rack, 255, model::SidechainTap::PreFader};
    CHECK(oobRack.clamped().index == static_cast<std::uint8_t>(base::kRacks - 1));

    const model::SidechainSource badTap {
        model::BusKind::Send, 5, static_cast<model::SidechainTap>(99)};
    CHECK(badTap.clamped().index == static_cast<std::uint8_t>(base::kSendBuses - 1));
    CHECK(badTap.clamped().tap == model::SidechainTap::PostFader);
}

TEST_CASE("multirack model: forEachPluginState visits every Multi-Rack instrument and FX chain slot and skips empty",
          "[model][multirack][plugin][d1.1]")
{
    auto p = model::newProject();
    p->scenes[0].tracks[2].plugin.state = "sha256:track-inst";
    p->scenes[3].tracks[5].insertFx[0].plugin.state = "sha256:insert-0";
    p->scenes[3].tracks[5].insertFx[1].plugin.state = "sha256:insert-1";
    p->scenes[3].tracks[5].extraInsertFx[0].plugin.state = "sha256:extra-insert-0";
    p->scenes[7].bus.deviceChain[1].plugin.state = "sha256:rack-bus-1";
    p->sendFx.plugin.state = "sha256:send-a-0";
    p->extraSendFx[0].plugin.state = "sha256:send-a-extra";
    p->sendBFx.plugin.state = "sha256:send-b-0";
    p->extraSendBFx[0].plugin.state = "sha256:send-b-extra";
    p->masterFx.plugin.state = "sha256:master-0";
    p->extraMasterFx[0].plugin.state = "sha256:master-extra";

    std::vector<std::string> found;
    model::forEachPluginState(*p, [&](const std::string& id) { found.push_back(id); });

    const std::vector<std::string> expected {
        "sha256:track-inst",    "sha256:insert-0",      "sha256:insert-1",     "sha256:extra-insert-0",
        "sha256:rack-bus-1",    "sha256:send-a-0",      "sha256:send-a-extra", "sha256:send-b-0",
        "sha256:send-b-extra",  "sha256:master-0",      "sha256:master-extra",
    };
    CHECK(found.size() == expected.size());
    for (const auto& id : expected)
    {
        INFO("expected id: " << id);
        CHECK(std::find(found.begin(), found.end(), id) != found.end());
    }
}
