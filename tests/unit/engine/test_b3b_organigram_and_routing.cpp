// PR-B3B Pass 2 QA: Authority Organigram BOMB #1 (Rack Mute/Solo, Ghost Key PreFader preservation, Zero-Cost Gate),
// BOMB #2 (Track Direct Out exclusivity, all-16-rack direct outputs, Send A/B OutputAssign), Track & Rack Sends
// Pre/Post-Fader, SceneImage, ParamApply & EngineBridge::setRackBus propagation.
#include "unit/engine/MixerTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/GainLaw.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/ParamApply.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/OutputRouter.h"
#include "engine/mix/OutputRouterStage.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

using mixertest::kN;

namespace
{
struct PassFx final : engine::mix::BusInsert
{
    void process(float*, float*) noexcept override {}
};

float maxAbs(const engine::StereoBlock& blk) noexcept
{
    float m = 0.0f;
    for (int i = 0; i < kN; ++i)
    {
        m = std::max(m, std::fabs(blk.l[i]));
        m = std::max(m, std::fabs(blk.r[i]));
    }
    return m;
}

float maxAbsPtr(const float* p) noexcept
{
    if (p == nullptr)
        return 0.0f;
    float m = 0.0f;
    for (int i = 0; i < kN; ++i)
        m = std::max(m, std::fabs(p[i]));
    return m;
}

void fillConst(engine::StereoBlock& blk, float l, float r) noexcept
{
    for (int i = 0; i < kN; ++i)
    {
        blk.l[i] = l;
        blk.r[i] = r;
    }
}

engine::AudioTopology allAnalogOutputs() noexcept
{
    engine::AudioTopology topo{};
    topo.outputs = static_cast<std::uint8_t>(
        (1u << static_cast<int>(engine::OutPort::Main)) | (1u << static_cast<int>(engine::OutPort::Out34)) |
        (1u << static_cast<int>(engine::OutPort::Out56)) | (1u << static_cast<int>(engine::OutPort::Out78)));
    return topo;
}

void settleRackStrip(engine::mix::Mixer& m, engine::BlockBuffers& b, const engine::mix::Hooks& h, int rack, int track,
                     bool ghostKey, int blocks = 6) noexcept
{
    for (int blk = 0; blk < blocks; ++blk)
    {
        m.beginTracks(b);
        fillConst(b.track[static_cast<std::size_t>(track)], 0.5f, 0.5f);
        m.stripTrackCell(rack, track, b.track[static_cast<std::size_t>(track)], m.trackSendTapScratch(track),
                         &m.trackSendBTapScratch(track), m.trackGainsScratch(track).data(),
                         m.trackMuteScratch(track).data(), nullptr, nullptr, nullptr, true, ghostKey,
                         m.trackResultSlot(track));
        m.endTracksSingleRack(rack, b);
        m.processRacks(b, h, nullptr);
        m.processSend(b, h);
        m.processMaster(b, h);
    }
}
} // namespace

TEST_CASE("b3b.bomb1: muted rack silences rackBus, Send A/B (even PreFader), Direct Out & PostFader SC; keeps Ghost "
          "Key PreFader",
          "[engine][mixer][b3b][bomb1]")
{
    mixertest::Rig rig;
    PassFx sendAFx, sendBFx;
    rig.hooks.sendFx = &sendAFx;
    rig.hooks.sendBFx = &sendBFx;
    rig.m().prepare(44100.0, kN);

    engine::fxbank::SidechainGraph sc;
    std::array<engine::fxbank::SidechainGraph::RouteEndpoint, engine::fxbank::kSparseFxSlots> routes{};
    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap{};
    for (auto& row : fxMap)
        row.fill(-1);
    fxMap[0][0] = 0; // Rack 0 Track 0 -> sparse key 0
    fxMap[0][1] = 1; // Rack 0 Track 1 -> sparse key 1
    fxMap[1][0] = 2; // Rack 1 Track 0 -> sparse key 2 (consumer for PreFader Ghost Key)
    fxMap[1][1] = 3; // Rack 1 Track 1 -> sparse key 3 (consumer for PostFader gated tap)
    // Rack 1 Track 0 FX slot 0 subscribes to Rack 0 Track 0 PreFader (Ghost Key)
    const int consumerPre = engine::fxbank::kInsertUnits * 2;
    // Rack 1 Track 1 FX slot 0 subscribes to Rack 0 Track 1 PostFader (must be gated when Rack 0 is muted!)
    const int consumerPost = engine::fxbank::kInsertUnits * 3;
    routes[static_cast<std::size_t>(consumerPre)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PreFader};
    routes[static_cast<std::size_t>(consumerPost)] = {model::BusKind::Track, 0, 1, model::SidechainTap::PostFader};
    sc.compileSparse(routes, fxMap, 0);
    sc.clear();
    rig.m().setSidechainGraph(&sc);

    CHECK(sc.hasGhostKey(0, 0));
    CHECK_FALSE(sc.hasGhostKey(0, 1));
    CHECK(sc.hasSubscribedTrackTap(0, 0));
    CHECK(sc.hasSubscribedTrackTap(0, 1));

    // Configure Rack 0 Tracks 0 & 1 with full PreFader Send A/B and Direct Out 3-4.
    engine::mix::StripParams sp{};
    sp.volume = 100;
    sp.send = 127;
    sp.sendB = 127;
    sp.preFader = true;
    sp.preFaderB = true;
    rig.m().setStrip(0, 0, sp, 0);
    rig.m().setStrip(0, 1, sp, 0);
    rig.m().setTrackOutput(0, 0, static_cast<std::uint8_t>(model::OutputAssign::Out34));
    rig.m().setTrackOutput(0, 1, static_cast<std::uint8_t>(model::OutputAssign::Out56));

    // Mute Rack 0 and settle its mute ramp.
    engine::mix::RackBusParams rp{};
    rp.volume = 100;
    rp.send = 127;
    rp.sendB = 127;
    rp.sendAPreFader = true;
    rp.sendBPreFader = true;
    rp.mute = true;
    rig.m().setRackBus(0, 0, rp, 0);

    engine::mix::OutputRouterStage router;
    router.prepare(44100.0);
    router.setTopology(allAnalogOutputs());
    REQUIRE(router.set(engine::mix::RoutingParam::AssignMode, base::Scope::ofScene(base::SceneIndex{0}), 0.0f));
    REQUIRE(router.set(engine::mix::RoutingParam::OutAssign,
                       base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}),
                       static_cast<float>(model::OutputAssign::Out34)));
    REQUIRE(router.set(engine::mix::RoutingParam::OutAssign,
                       base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{1}),
                       static_cast<float>(model::OutputAssign::Out56)));

    for (int blk = 0; blk < 6; ++blk)
    {
        sc.beginBlock();
        rig.m().beginTracks(*rig.b);
        fillConst(rig.b->track[0], 0.4f, 0.4f);
        fillConst(rig.b->track[1], 0.6f, 0.6f);
        rig.m().stripTrackCell(0, 0, rig.b->track[0], rig.m().trackSendTapScratch(0), &rig.m().trackSendBTapScratch(0),
                               rig.m().trackGainsScratch(0).data(), rig.m().trackMuteScratch(0).data(), nullptr,
                               nullptr, nullptr, true, sc.hasGhostKey(0, 0), rig.m().trackResultSlot(0));
        rig.m().stripTrackCell(0, 1, rig.b->track[1], rig.m().trackSendTapScratch(1), &rig.m().trackSendBTapScratch(1),
                               rig.m().trackGainsScratch(1).data(), rig.m().trackMuteScratch(1).data(), nullptr,
                               nullptr, nullptr, true, sc.hasGhostKey(0, 1), rig.m().trackResultSlot(1));
        rig.m().endTracksSingleRack(0, *rig.b);
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        rig.m().processSend(*rig.b, rig.hooks);
        rig.m().processMaster(*rig.b, rig.hooks);
        sc.endBlock();
    }

    REQUIRE(rig.m().rackMuteSettledClosed(0));
    CHECK(maxAbs(rig.b->mainBus) == 0.0f);
    CHECK_FALSE(rig.m().sendBusUsed());
    CHECK_FALSE(rig.m().sendBusBUsed());
    CHECK_FALSE(rig.m().sendReturnActive());
    CHECK_FALSE(rig.m().sendBReturnActive());
    CHECK(rig.b->rackStripOut[0] == 0u);
    CHECK((rig.m().stripOutputMask() & 0x3u) == 0u);

    // OutputRouterStage produces zero audio on MAIN, OUT 3-4, OUT 5-6 for muted Rack 0.
    router.process(*rig.b, rig.m());
    router.output(*rig.b);
    CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Main)]) == 0.0f);
    CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Out34)]) == 0.0f);
    CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Out56)]) == 0.0f);

    // Ghost Key check: PreFader tap (Rack 0 Track 0) IS preserved, PostFader tap (Rack 0 Track 1) is silent/null!
    sc.beginBlock();
    rig.m().beginTracks(*rig.b);
    fillConst(rig.b->track[0], 0.4f, 0.4f);
    fillConst(rig.b->track[1], 0.6f, 0.6f);
    rig.m().stripTrackCell(0, 0, rig.b->track[0], rig.m().trackSendTapScratch(0), &rig.m().trackSendBTapScratch(0),
                           rig.m().trackGainsScratch(0).data(), rig.m().trackMuteScratch(0).data(), nullptr, nullptr,
                           nullptr, true, sc.hasGhostKey(0, 0), rig.m().trackResultSlot(0));
    rig.m().stripTrackCell(0, 1, rig.b->track[1], rig.m().trackSendTapScratch(1), &rig.m().trackSendBTapScratch(1),
                           rig.m().trackGainsScratch(1).data(), rig.m().trackMuteScratch(1).data(), nullptr, nullptr,
                           nullptr, true, sc.hasGhostKey(0, 1), rig.m().trackResultSlot(1));
    const float* preL = nullptr;
    const float* preR = nullptr;
    const float* postL = nullptr;
    const float* postR = nullptr;
    sc.resolveKeySparse(consumerPre, preL, preR);
    sc.resolveKeySparse(consumerPost, postL, postR);
    REQUIRE(preL != nullptr);
    CHECK(preL[0] == Catch::Approx(0.4f));
    CHECK(maxAbsPtr(postL) == 0.0f);
    sc.endBlock();

    // Also verify 1D stripTrack / endTracks path gates Send A/B, Direct Out, and PostFader SC on muted parent rack.
    for (int k = 0; k < engine::kTracks; ++k)
        rig.m().trackResultSlot(k) = {};
    rig.m().setTrackRackBus(0, 0, 0);
    sc.beginBlock();
    rig.m().beginTracks(*rig.b);
    fillConst(rig.b->track[0], 0.5f, 0.5f);
    rig.m().stripTrack(0, *rig.b, rig.hooks, true);
    rig.m().endTracks(*rig.b);
    CHECK_FALSE(rig.m().sendBusUsed());
    CHECK_FALSE(rig.m().sendBusBUsed());
    CHECK(rig.b->rackStripOut[0] == 0u);
    CHECK((rig.m().stripOutputMask() & 1u) == 0u);
    sc.endBlock();
}

TEST_CASE("b3b.bomb1: Rack Solo gates non-soloed racks across rackBus, sends and direct outs",
          "[engine][mixer][b3b][bomb1]")
{
    mixertest::Rig rig;
    PassFx sendAFx;
    rig.hooks.sendFx = &sendAFx;
    rig.m().prepare(44100.0, kN);

    engine::mix::RackBusParams r0{}, r2{};
    r0.volume = 100;
    r0.solo = false;
    r2.volume = 100;
    r2.solo = true;
    rig.m().setRackBus(0, 0, r0, 0);
    rig.m().setRackBus(0, 2, r2, 0);

    engine::mix::StripParams sp{};
    sp.volume = 100;
    sp.send = 127;
    sp.preFader = true;
    rig.m().setStrip(0, 0, sp, 0);
    rig.m().setStrip(2, 0, sp, 0);
    rig.m().setTrackOutput(0, 0, static_cast<std::uint8_t>(model::OutputAssign::Out34));
    rig.m().setTrackOutput(2, 0, static_cast<std::uint8_t>(model::OutputAssign::Out56));

    engine::mix::OutputRouterStage router;
    router.prepare(44100.0);
    router.setTopology(allAnalogOutputs());

    for (int blk = 0; blk < 6; ++blk)
    {
        rig.m().beginTracks(*rig.b);
        fillConst(rig.b->track[0], 0.7f, 0.7f);
        rig.m().stripTrackCell(0, 0, rig.b->track[0], rig.m().trackSendTapScratch(0), &rig.m().trackSendBTapScratch(0),
                               rig.m().trackGainsScratch(0).data(), rig.m().trackMuteScratch(0).data(), nullptr,
                               nullptr, nullptr, true, false, rig.m().trackResultSlot(0));
        rig.m().endTracksSingleRack(0, *rig.b);

        fillConst(rig.b->track[0], 0.25f, 0.25f);
        rig.m().stripTrackCell(2, 0, rig.b->track[0], rig.m().trackSendTapScratch(0), &rig.m().trackSendBTapScratch(0),
                               rig.m().trackGainsScratch(0).data(), rig.m().trackMuteScratch(0).data(), nullptr,
                               nullptr, nullptr, true, false, rig.m().trackResultSlot(0));
        rig.m().endTracksSingleRack(2, *rig.b);

        rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        rig.m().processSend(*rig.b, rig.hooks);
        rig.m().processMaster(*rig.b, rig.hooks);
    }

    CHECK(rig.m().audibleRackMask() == (1u << 2));
    CHECK(rig.b->rackStripOut[0] == 0u);
    CHECK((rig.b->rackStripOut[2] & 1u) != 0u);
    // Only Rack 2 Track 0 (0.25 * 0.5 send gain) should contribute to sendBus, never Rack 0 Track 0 (0.7)!
    CHECK(rig.b->sendBus.l[0] == Catch::Approx(0.25f * static_cast<float>(dsp::GainLaw::sendGain(127))).margin(1e-4f));

    router.process(*rig.b, rig.m());
    router.output(*rig.b);
    CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Out34)]) == 0.0f);
    REQUIRE(rig.b->port[2 * static_cast<int>(engine::OutPort::Out56)] != nullptr);
    CHECK(rig.b->port[2 * static_cast<int>(engine::OutPort::Out56)][0] == Catch::Approx(0.25f).margin(1e-4f));
}

TEST_CASE("b3b.bomb1: muted and settled rack with no Ghost Key and no FX tails enters Zero-Cost Gate",
          "[engine][b3b][bomb1]")
{
    auto eng = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg{};
    eng->prepare(cfg);

    auto proj = model::newProject();
    // Rack 3 Thru on Track 0 fed non-zero Line In, muted on RackBus.
    proj->scenes[3].tracks[0].type = model::TrackType::Thru;
    proj->scenes[3].tracks[0].inputSource = model::input::kCodeLine;
    proj->scenes[3].tracks[0].volume = 127;
    proj->scenes[3].tracks[0].output = model::OutputAssign::Out34;
    proj->scenes[3].bus.mute = true;
    const auto im3 = engine::scene::buildSceneImage(*proj, 3, eng->fx());
    {
        base::rt::ScopedRealtimeThread rt;
        eng->installScene(*im3);
    }

    alignas(16) std::array<float, kN> inL{}, inR{};
    inL.fill(0.5f);
    inR.fill(0.5f);
    const float* ins[2] = {inL.data(), inR.data()};
    std::array<float*, engine::Engine::kOutputs> outs{};
    std::array<std::array<float, kN>, engine::Engine::kOutputs> outBufs{};
    for (int i = 0; i < engine::Engine::kOutputs; ++i)
        outs[static_cast<std::size_t>(i)] = outBufs[static_cast<std::size_t>(i)].data();

    for (int b = 0; b < 8; ++b)
    {
        for (auto& buf : outBufs)
            buf.fill(0.0f);
        const engine::AudioIO io{ins, 2, outs.data(), engine::Engine::kOutputs, kN, 0, 0};
        eng->process(io);
    }

    CHECK(eng->mixer().rackMuteSettledClosed(3));
    CHECK(eng->mixer().trackPeak(3, 0) == 0.0f);
    CHECK((eng->mixer().rackOutputMask() & (1u << 3)) == 0u);
    CHECK(maxAbsPtr(outs[0]) == 0.0f);                                            // Main L
    CHECK(maxAbsPtr(outs[2 * static_cast<int>(engine::OutPort::Out34)]) == 0.0f); // Out 3-4 L
}

TEST_CASE("b3b.bomb2: track direct-out exclusivity, all-16-rack simultaneous outputs & Send A/B OutputAssign",
          "[engine][mixer][routing][b3b][bomb2]")
{
    SECTION("isExclusiveDirectOut classifies all 13 OutputAssign indices accurately")
    {
        using engine::mix::Mixer;
        CHECK_FALSE(Mixer::isExclusiveDirectOut(0)); // Master
        CHECK_FALSE(Mixer::isExclusiveDirectOut(1)); // Out12
        CHECK(Mixer::isExclusiveDirectOut(2));       // Out34
        CHECK(Mixer::isExclusiveDirectOut(3));       // Out56
        CHECK(Mixer::isExclusiveDirectOut(4));       // Out78
        CHECK_FALSE(Mixer::isExclusiveDirectOut(5)); // Mono1
        CHECK_FALSE(Mixer::isExclusiveDirectOut(6)); // Mono2
        for (std::uint8_t oa = 7; oa <= 12; ++oa)    // Mono3..Mono8
            CHECK(Mixer::isExclusiveDirectOut(oa));
        CHECK_FALSE(Mixer::isExclusiveDirectOut(13));
    }

    SECTION("Direct-out tracks bypass MAIN and emit simultaneously from non-focused Racks 1, 3 & 15")
    {
        mixertest::Rig rig;
        rig.m().prepare(44100.0, kN);
        engine::mix::OutputRouterStage router;
        router.prepare(44100.0);
        router.setTopology(allAnalogOutputs());
        router.setScene(0); // Focused Rack is 0!

        // Focused Rack 0 Track 0 -> Out34 (0.20f)
        // Non-focused Rack 1 Track 2 -> Out56 (0.35f)
        // Non-focused Rack 3 Track 4 -> Out78 (0.50f)
        // Non-focused Rack 15 Track 15 -> Out34 (0.10f) -> sums with Rack 0 Track 0 on Out34!
        rig.m().setScene(0, 0);
        rig.m().setTrackOutput(0, 0, static_cast<std::uint8_t>(model::OutputAssign::Out34));
        rig.m().setTrackOutput(1, 2, static_cast<std::uint8_t>(model::OutputAssign::Out56));
        rig.m().setTrackOutput(3, 4, static_cast<std::uint8_t>(model::OutputAssign::Out78));
        rig.m().setTrackOutput(15, 15, static_cast<std::uint8_t>(model::OutputAssign::Out34));
        REQUIRE(router.set(engine::mix::RoutingParam::OutAssign,
                           base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}),
                           static_cast<float>(model::OutputAssign::Out34)));

        // Out-of-range track output clamped to 0.
        rig.m().setTrackOutput(0, 5, 99);
        CHECK(rig.m().trackOutput(0, 5) == 0u);

        for (int blk = 0; blk < 5; ++blk)
        {
            rig.m().beginTracks(*rig.b);
            auto renderOne = [&](int r, int t, float val)
            {
                for (int k = 0; k < engine::kTracks; ++k)
                    rig.m().trackResultSlot(k) = {};
                fillConst(rig.b->track[static_cast<std::size_t>(t)], val, val);
                rig.m().stripTrackCell(r, t, rig.b->track[static_cast<std::size_t>(t)], rig.m().trackSendTapScratch(t),
                                       &rig.m().trackSendBTapScratch(t), rig.m().trackGainsScratch(t).data(),
                                       rig.m().trackMuteScratch(t).data(), nullptr, nullptr, nullptr, true, false,
                                       rig.m().trackResultSlot(t));
                rig.m().endTracksSingleRack(r, *rig.b);
            };
            renderOne(1, 2, 0.35f);
            renderOne(3, 4, 0.50f);
            renderOne(15, 15, 0.10f);
            // Render focused Rack 0 LAST so b.track[0] holds Rack 0 Track 0's signal for `tracks`.
            renderOne(0, 0, 0.20f);

            rig.m().processRacks(*rig.b, rig.hooks, nullptr);
            rig.m().processSend(*rig.b, rig.hooks);
            rig.m().processMaster(*rig.b, rig.hooks);
            router.process(*rig.b, rig.m());
            router.output(*rig.b);
        }

        // ZERO double output on MAIN (all 4 tracks are exclusive direct-outs).
        CHECK(maxAbs(rig.b->mainBus) == 0.0f);
        CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Main)]) == 0.0f);

        const float* out34 = rig.b->port[2 * static_cast<int>(engine::OutPort::Out34)];
        const float* out56 = rig.b->port[2 * static_cast<int>(engine::OutPort::Out56)];
        const float* out78 = rig.b->port[2 * static_cast<int>(engine::OutPort::Out78)];
        REQUIRE(out34 != nullptr);
        REQUIRE(out56 != nullptr);
        REQUIRE(out78 != nullptr);
        // Focused Rack 0 Track 0 (0.20) is NOT double-summed; adds once with Rack 15 Track 15 (0.10) = 0.30!
        CHECK(out34[kN - 1] == Catch::Approx(0.30f).margin(1e-4f));
        CHECK(out56[kN - 1] == Catch::Approx(0.35f).margin(1e-4f));
        CHECK(out78[kN - 1] == Catch::Approx(0.50f).margin(1e-4f));
    }

    SECTION("Send A and Send B output assignment routes to Master, Out34, Out56, Out78 without MAIN leak")
    {
        mixertest::Rig rig;
        PassFx sendAFx, sendBFx;
        rig.hooks.sendFx = &sendAFx;
        rig.hooks.sendBFx = &sendBFx;
        rig.m().prepare(44100.0, kN);

        engine::mix::OutputRouterStage router;
        router.prepare(44100.0);
        router.setTopology(allAnalogOutputs());

        // Invalid send outputs fall back to Master (0).
        rig.m().setSendOutput(0, 1); // Out12 invalid for Send
        CHECK(rig.m().sendOutput(0) == 0u);
        rig.m().setSendOutput(1, 5); // Mono1 invalid for Send
        CHECK(rig.m().sendOutput(1) == 0u);

        rig.m().setSendOutput(0, static_cast<std::uint8_t>(model::OutputAssign::Out34));
        rig.m().setSendOutput(1, static_cast<std::uint8_t>(model::OutputAssign::Out78));
        CHECK(rig.m().sendOutput(0) == 2u);
        CHECK(rig.m().sendOutput(1) == 4u);

        engine::mix::StripParams sp{};
        sp.volume = 0; // silence main output so only PreFader sends are active
        sp.send = 127;
        sp.sendB = 127;
        sp.preFader = true;
        sp.preFaderB = true;
        rig.m().setStrip(0, 0, sp, 0);

        for (int blk = 0; blk < 5; ++blk)
        {
            rig.m().beginTracks(*rig.b);
            fillConst(rig.b->track[0], 0.4f, 0.4f);
            rig.m().stripTrack(0, *rig.b, rig.hooks, true);
            rig.m().endTracks(*rig.b);
            rig.m().processRacks(*rig.b, rig.hooks, nullptr);
            rig.m().processSend(*rig.b, rig.hooks);
            rig.m().processMaster(*rig.b, rig.hooks);
            router.process(*rig.b, rig.m());
            router.output(*rig.b);
        }

        CHECK(maxAbs(rig.b->mainBus) == 0.0f);
        CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Main)]) == 0.0f);
        REQUIRE(rig.b->port[2 * static_cast<int>(engine::OutPort::Out34)] != nullptr);
        REQUIRE(rig.b->port[2 * static_cast<int>(engine::OutPort::Out78)] != nullptr);
        CHECK(rig.b->port[2 * static_cast<int>(engine::OutPort::Out34)][kN - 1] > 0.1f);
        CHECK(rig.b->port[2 * static_cast<int>(engine::OutPort::Out78)][kN - 1] > 0.1f);

        // Switching Send A -> Out56 and Send B -> Master routes cleanly.
        rig.m().setSendOutput(0, static_cast<std::uint8_t>(model::OutputAssign::Out56));
        rig.m().setSendOutput(1, static_cast<std::uint8_t>(model::OutputAssign::Master));
        rig.m().beginTracks(*rig.b);
        fillConst(rig.b->track[0], 0.4f, 0.4f);
        rig.m().stripTrack(0, *rig.b, rig.hooks, true);
        rig.m().endTracks(*rig.b);
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        rig.m().processSend(*rig.b, rig.hooks);
        rig.m().processMaster(*rig.b, rig.hooks);
        router.process(*rig.b, rig.m());
        router.output(*rig.b);

        CHECK(maxAbs(rig.b->mainBus) > 0.1f);
        CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Out34)]) == 0.0f);
        CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Out56)]) > 0.1f);
        CHECK(maxAbsPtr(rig.b->port[2 * static_cast<int>(engine::OutPort::Out78)]) == 0.0f);
    }
}

TEST_CASE("b3b.sends: Track and Rack Pre-Fader vs Post-Fader sends (constant & ramped) + SceneImage/ParamApply",
          "[engine][mixer][b3b][sends]")
{
    SECTION("Track Pre-Fader sends audio when fader == 0; Post-Fader is silent when fader == 0")
    {
        mixertest::Rig rig;
        PassFx sendAFx, sendBFx;
        rig.hooks.sendFx = &sendAFx;
        rig.hooks.sendBFx = &sendBFx;
        rig.m().prepare(44100.0, kN);

        engine::mix::StripParams pre{};
        pre.volume = 0;
        pre.send = 127;
        pre.sendB = 127;
        pre.preFader = true;
        pre.preFaderB = true;
        rig.m().setStrip(0, 0, pre, 0);
        settleRackStrip(rig.m(), *rig.b, rig.hooks, 0, 0, false);

        CHECK(maxAbs(rig.b->rackBus[0]) == 0.0f);
        CHECK(maxAbs(rig.b->sendBus) > 0.1f);
        CHECK(maxAbs(rig.b->sendBusB) > 0.1f);

        // Post-Fader with fader == 0 silences both Send A and Send B.
        engine::mix::StripParams post = pre;
        post.preFader = false;
        post.preFaderB = false;
        rig.m().setStrip(0, 0, post, 0);
        settleRackStrip(rig.m(), *rig.b, rig.hooks, 0, 0, false);
        CHECK(maxAbs(rig.b->sendBus) == 0.0f);
        CHECK(maxAbs(rig.b->sendBusB) == 0.0f);

        // Ramped transition check (busy == true): raising fader 0 -> 100 in Post-Fader mode wakes both sends.
        post.volume = 100;
        post.send = 100;
        post.sendB = 100;
        rig.m().setStrip(0, 0, post, 0);
        rig.m().beginTracks(*rig.b);
        fillConst(rig.b->track[0], 0.5f, 0.5f);
        rig.m().stripTrackCell(0, 0, rig.b->track[0], rig.m().trackSendTapScratch(0), &rig.m().trackSendBTapScratch(0),
                               rig.m().trackGainsScratch(0).data(), rig.m().trackMuteScratch(0).data(), nullptr,
                               nullptr, nullptr, true, false, rig.m().trackResultSlot(0));
        rig.m().endTracksSingleRack(0, *rig.b);
        CHECK(rig.b->sendBus.l[kN - 1] > 0.01f);
        CHECK(rig.b->sendBusB.l[kN - 1] > 0.01f);
    }

    SECTION("Rack Pre-Fader sends audio when rack fader == 0; Post-Fader is silent when rack fader == 0")
    {
        mixertest::Rig rig;
        PassFx sendAFx, sendBFx;
        rig.hooks.sendFx = &sendAFx;
        rig.hooks.sendBFx = &sendBFx;
        rig.m().prepare(44100.0, kN);

        engine::mix::RackBusParams rp{};
        rp.volume = 0;
        rp.send = 127;
        rp.sendB = 127;
        rp.sendAPreFader = true;
        rp.sendBPreFader = true;
        rig.m().setRackBus(0, 2, rp, 0);

        for (int blk = 0; blk < 6; ++blk)
        {
            rig.b->mainBus.clear();
            rig.b->sendBus.clear();
            rig.b->sendBusB.clear();
            rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << 2);
            fillConst(rig.b->rackBus[2], 0.5f, 0.5f);
            rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        }
        CHECK(maxAbs(rig.b->mainBus) == 0.0f);
        CHECK(maxAbs(rig.b->sendBus) > 0.1f);
        CHECK(maxAbs(rig.b->sendBusB) > 0.1f);

        rp.sendAPreFader = false;
        rp.sendBPreFader = false;
        rig.m().setRackBus(0, 2, rp, 0);
        for (int blk = 0; blk < 6; ++blk)
        {
            rig.b->mainBus.clear();
            rig.b->sendBus.clear();
            rig.b->sendBusB.clear();
            rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << 2);
            fillConst(rig.b->rackBus[2], 0.5f, 0.5f);
            rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        }
        CHECK(maxAbs(rig.b->sendBus) == 0.0f);
        CHECK(maxAbs(rig.b->sendBusB) == 0.0f);

        // Ramped Rack transition (busy == true).
        rp.volume = 100;
        rig.m().setRackBus(0, 2, rp, 0);
        rig.b->mainBus.clear();
        rig.b->sendBus.clear();
        rig.b->sendBusB.clear();
        rig.b->activeRacksMask = static_cast<std::uint16_t>(1u << 2);
        fillConst(rig.b->rackBus[2], 0.5f, 0.5f);
        rig.m().processRacks(*rig.b, rig.hooks, nullptr);
        CHECK(rig.b->sendBus.l[kN - 1] > 0.01f);
        CHECK(rig.b->sendBusB.l[kN - 1] > 0.01f);
    }

    SECTION("SceneImage, ParamApply & EngineBridge::setRackBus propagate Pre/Post and Send A/B OutputAssign")
    {
        auto eng = std::make_unique<engine::Engine>();
        engine::EngineConfig cfg{};
        eng->prepare(cfg);

        auto proj = model::newProject();
        proj->settings.sendAOutput = model::OutputAssign::Out34;
        proj->settings.sendBOutput = model::OutputAssign::Out78;
        proj->scenes[4].tracks[3].send.preFader = true;
        proj->scenes[4].tracks[3].send.preFaderB = false;
        proj->scenes[4].tracks[3].output = model::OutputAssign::Out56;
        proj->scenes[4].bus.sendAPreFader = true;
        proj->scenes[4].bus.sendBPreFader = true;

        const auto im = engine::scene::buildSceneImage(*proj, 4, eng->fx());
        CHECK(im->sendAOutput == static_cast<std::uint8_t>(model::OutputAssign::Out34));
        CHECK(im->sendBOutput == static_cast<std::uint8_t>(model::OutputAssign::Out78));
        CHECK(im->tracks[3].strip.preFader);
        CHECK_FALSE(im->tracks[3].strip.preFaderB);
        CHECK(im->rackBuses[4].sendAPreFader);
        CHECK(im->rackBuses[4].sendBPreFader);

        // ParamApply updates live engine state.
        const auto trScope = base::Scope::ofTrack(base::SceneIndex{4}, base::TrackIndex{3});
        const auto scScope = base::Scope::ofScene(base::SceneIndex{4});
        CHECK(engine::bridge::applyParam(*eng, params::ParamId::TrackSendAPreFader, trScope, 1.0f));
        CHECK(engine::bridge::applyParam(*eng, params::ParamId::TrackSendBPreFader, trScope, 1.0f));
        CHECK(engine::bridge::applyParam(*eng, params::ParamId::RackSendAPreFader, scScope, 1.0f));
        CHECK(engine::bridge::applyParam(*eng, params::ParamId::RackSendBPreFader, scScope, 0.0f));
        CHECK(engine::bridge::applyParam(*eng, params::ParamId::ProjectSendAOutput, base::Scope::project(), 3.0f));
        CHECK(engine::bridge::applyParam(*eng, params::ParamId::ProjectSendBOutput, base::Scope::project(), 2.0f));
        CHECK(engine::bridge::applyParam(*eng, params::ParamId::TrackOutput, trScope, 4.0f));
        CHECK_FALSE(engine::bridge::applyParam(*eng, params::ParamId::RackSendAPreFader, base::Scope::project(), 1.0f));
        CHECK_FALSE(engine::bridge::applyParam(*eng, params::ParamId::TrackOutput, base::Scope::project(), 2.0f));

        CHECK(eng->mixer().strip(4, 3).preFader);
        CHECK(eng->mixer().strip(4, 3).preFaderB);
        CHECK(eng->mixer().rackBus(4).sendAPreFader);
        CHECK_FALSE(eng->mixer().rackBus(4).sendBPreFader);
        CHECK(eng->mixer().sendOutput(0) == 3u);
        CHECK(eng->mixer().sendOutput(1) == 2u);
        CHECK(eng->mixer().trackOutput(4, 3) == 4u);

        // EngineBridge::setRackBus propagates sendAPreFader / sendBPreFader across lock-free queue.
        engine::bridge::EngineBridge bridge(*eng);
        engine::mix::RackBusParams bp{};
        bp.volume = 90;
        bp.sendAPreFader = false;
        bp.sendBPreFader = true;
        REQUIRE(bridge.setRackBus(4, 4, bp));
        bridge.drain(*eng);
        CHECK(eng->mixer().rackBus(4).volume == 90);
        CHECK_FALSE(eng->mixer().rackBus(4).sendAPreFader);
        CHECK(eng->mixer().rackBus(4).sendBPreFader);
    }
}
