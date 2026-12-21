// PR-COV-2 Pass 2: comprehensive unit & branch coverage for domain::EngineSync (src/domain/EngineSync.cpp).
// Exercises installProject (both overloads, with/without sampleHook & onBatch), sendParam, syncFxSlot,
// syncFxSidechain, syncGlobalFx, installScene/Pattern/Motion/Arrangement (including queue-full failure paths),
// and every edit::Structure branch, scope guard, deduplication, and RackBus clamping path in EngineSync::apply.
#include "domain/EngineSync.h"

#include "base/Limits.h"
#include "base/Types.h"
#include "base/rt/RealtimeContract.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "edit/ChangeSet.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/EngineMsg.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/XyFx.h"
#include "engine/mix/Mixer.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/notes/TrackSettings.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/Arranger.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/Sequencer.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Enums.h"
#include "model/LfoLaw.h"
#include "model/Pattern.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using domain::ChainAddress;
using domain::ChainTarget;
using edit::ChangeSet;
using edit::ParamChange;
using edit::StructuralChange;
using edit::Structure;
using engine::Engine;
using engine::bridge::ControlId;
using model::BusKind;
using model::EffectType;
using model::SidechainSource;
using model::SidechainTap;
using params::ParamId;

namespace
{
void runBlocks(Engine& eng, int blocks)
{
    std::vector<float> inL(engine::kBlockFrames, 0.0f);
    std::vector<float> inR(engine::kBlockFrames, 0.0f);
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::array<float*, Engine::kOutputs> out{};
    for (int ch = 0; ch < Engine::kOutputs; ++ch)
    {
        out[static_cast<std::size_t>(ch)] = bufs[static_cast<std::size_t>(ch)].data();
    }
    std::array<const float*, 2> in{inL.data(), inR.data()};
    for (int block = 0; block < blocks; ++block)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

base::Scope sceneScope(int scene)
{
    return base::Scope::ofScene(base::SceneIndex{scene});
}

base::Scope trackScope(int scene, int track)
{
    return base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track});
}

std::uint64_t expectedSendAllParamCount()
{
    std::uint64_t total = 0;
    for (const auto& sp : params::catalogue())
    {
        if (sp.has(params::kLockOnly))
        {
            continue;
        }
        if (sp.scope == params::ParamScope::Project)
        {
            ++total;
        }
        else if (sp.scope == params::ParamScope::Scene)
        {
            total += static_cast<std::uint64_t>(base::kScenes);
        }
    }
    return total;
}

struct SyncRig
{
    std::unique_ptr<Engine> engine = []
    {
        auto eng = std::make_unique<Engine>();
        eng->prepare(engine::EngineConfig{});
        return eng;
    }();
    engine::bridge::EngineBridge bridge{*engine};
    domain::EngineSync sync{bridge, engine->fx()};
    std::vector<std::pair<int, int>> sampleCalls;

    void attachSampleHook()
    {
        sampleCalls.clear();
        sync.setSampleHook([this](const model::Project&, int sc, int tr) { sampleCalls.emplace_back(sc, tr); });
    }

    void detachSampleHook()
    {
        sampleCalls.clear();
        sync.setSampleHook({});
    }

    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
    }

    void drainAll()
    {
        for (int round = 0; round < 32 && bridge.queuedApprox() > 0; ++round)
        {
            settle(4);
        }
        settle(4);
    }

    int fillQueue()
    {
        int pushed = 0;
        constexpr int kGuard = static_cast<int>(engine::bridge::EngineBridge::kMsgCapacity) + 32;
        while (pushed < kGuard && bridge.control(ControlId::Shift, 0.0f, false))
        {
            ++pushed;
        }
        return pushed;
    }

    void verifyFxSlotMatchesModel(const model::Project& proj, int scene, const ChainAddress& addr, ::fx::SlotKind kind)
    {
        const int globalSlot = domain::toGlobalFxSlot(addr);
        REQUIRE(globalSlot >= 0);
        const auto& modelSlot = domain::chainSlotOf(proj, scene, addr);
        const auto expected = engine::fxbank::settingsOf(modelSlot, kind, engine->fx().types(kind));
        const auto& actual = engine->fxScene(scene).slot[static_cast<std::size_t>(globalSlot)];
        CHECK(actual.type == expected.type);
        CHECK(actual.bypass == expected.bypass);
        CHECK(actual.optionMask == expected.optionMask);
        CHECK(actual.sidechain == expected.sidechain);
        if (expected.type >= 0)
        {
            for (int k = 0; k < base::kKnobs; ++k)
            {
                CHECK(actual.params[k] == Catch::Approx(expected.params[k]));
            }
            for (int opt = 0; opt < engine::fxbank::kSlotOptions; ++opt)
            {
                if (((expected.optionMask >> opt) & 1u) != 0)
                {
                    CHECK(actual.options[opt] == expected.options[opt]);
                }
            }
        }
    }
};

model::EffectSlot makeFilterSlot(bool bypass, int type1, int type2, double cutoff, SidechainSource sc)
{
    model::EffectSlot slot;
    slot.type = EffectType::MultiModeFilter;
    slot.bypass = bypass;
    slot.type1 = type1;
    slot.type2 = type2;
    slot.params = {cutoff, 0.35, 0.2, 0.4, 0.5, 0.8};
    slot.sidechain = sc;
    return slot;
}

model::EffectSlot makeDelaySlot(EffectType type, bool bypass, bool syncFlag, int mode, SidechainSource sc)
{
    model::EffectSlot slot;
    slot.type = type;
    slot.bypass = bypass;
    slot.sync = syncFlag;
    slot.type1 = mode;
    slot.params = {0.25, 0.5, 0.4, 0.3, 0.6, 0.7};
    slot.sidechain = sc;
    return slot;
}

model::EffectSlot makeMasterCompSlot(bool bypass, bool lookAhead, int knee, int detect, SidechainSource sc)
{
    model::EffectSlot slot;
    slot.type = EffectType::Compressor;
    slot.bypass = bypass;
    slot.lookAhead = lookAhead;
    slot.type1 = knee;
    slot.type2 = detect;
    slot.params = {0.3, 0.4, 0.5, 0.6, 0.7, 0.9};
    slot.sidechain = sc;
    return slot;
}

std::unique_ptr<model::Project> makeRichProject()
{
    auto proj = model::newProject();
    proj->settings.tempo = 137.5;
    proj->settings.sendBReturnVolume = 88;
    proj->settings.currentScene = 2;
    proj->routing.fxMode = model::FxMode::Both;
    proj->routing.assignMode = model::AssignMode::MasterPlus6;
    proj->routing.headphoneSource = 1;

    // Scene 0 Track 0: Sample track with full playback, envelope, slices, LFO + syncTable, and motion lanes.
    auto& sampleTr = proj->scenes[0].tracks[0];
    sampleTr.type = model::TrackType::Sample;
    sampleTr.triggerMode = model::TriggerMode::Gate;
    sampleTr.chokeGroup = 3;
    sampleTr.volume = 77;
    sampleTr.pan = -15;
    sampleTr.mute = false;
    sampleTr.solo = false;
    sampleTr.muteMode = model::MuteMode::Steps;
    sampleTr.output = model::OutputAssign::Out34;
    sampleTr.send.amount = 45;
    sampleTr.send.amountB = 60;
    sampleTr.send.channel = 1;
    sampleTr.playback.start = 128;
    sampleTr.playback.loopStart = 256;
    sampleTr.playback.length = 4096;
    sampleTr.playback.loop = true;
    sampleTr.playback.reverse = true;
    sampleTr.playback.pitchCents = -250;
    sampleTr.playback.stretch = model::StretchMode::MasterTempo;
    sampleTr.playback.sample = "sha256:sample0";
    sampleTr.ampEnv.attack = 0.25;
    sampleTr.ampEnv.hold = 0.5;
    sampleTr.ampEnv.release = 0.75;
    sampleTr.ampEnv.volume = 110;
    sampleTr.ampEnv.sync = true;
    sampleTr.ampEnv.velocitySensitive = false;
    sampleTr.ampEnv.retrigger = true;
    sampleTr.ampEnv.attackCurve = model::EnvelopeCurve::Curve;
    sampleTr.ampEnv.releaseCurve = model::EnvelopeCurve::Curve;
    sampleTr.slices.gridCount = 8;
    sampleTr.slices.grids = {0, 512, 1024, 2048};
    sampleTr.slices.colours = {1, 2, -1, 5};
    sampleTr.lfo.speed = 42.0;
    sampleTr.lfo.depth = 80;
    sampleTr.lfo.phaseOffset = 16;
    sampleTr.lfo.shape = model::LfoShape::Triangle;
    sampleTr.lfo.triggerMode = model::LfoTriggerMode::Free;
    sampleTr.lfo.triggerOn = model::LfoTriggerOn::Both;
    sampleTr.lfo.sync = true;
    sampleTr.lfo.syncTable = model::lfo::SyncTable::Musical;
    sampleTr.lfo.destination = "track.volume";

    model::MotionLane volLane;
    volLane.param = "track.volume";
    volLane.pattern = 0;
    volLane.points = {{0.0, 20.0, {}}, {8.0, 100.0, {}}};
    model::MotionLane muteLane;
    muteLane.param = "track.mute";
    muteLane.pattern = 1;
    muteLane.points = {{0.0, 0.0, {}}, {4.0, 1.0, {}}};
    model::MotionLane unknownLane;
    unknownLane.param = "nonexistent.param";
    unknownLane.pattern = 2;
    unknownLane.points = {{0.0, 0.5, {}}};
    sampleTr.motion = {volLane, muteLane, unknownLane};

    // Scene 0 Tracks 1..4: Thru, Midi, As1, Plugin.
    auto& thruTr = proj->scenes[0].tracks[1];
    thruTr.type = model::TrackType::Thru;
    thruTr.inputSource = 3;
    thruTr.thruBypass = true;
    thruTr.output = model::OutputAssign::Out56;

    auto& midiTr = proj->scenes[0].tracks[2];
    midiTr.type = model::TrackType::Midi;
    midiTr.midi.notes = {64, 4, 7, 0};
    midiTr.midi.length = 2.5;
    midiTr.midi.velocity = 99;
    midiTr.seq.transpose = 5;
    midiTr.midiScale.type = 2;
    midiTr.midiScale.position = 1;
    midiTr.midiScale.rootNote = 62;

    auto& as1Tr = proj->scenes[0].tracks[3];
    as1Tr.type = model::TrackType::As1;
    as1Tr.midi.notes = {48, 0, 0, 0};
    as1Tr.midi.length = 1.5;

    auto& pluginTr = proj->scenes[0].tracks[4];
    pluginTr.type = model::TrackType::Plugin;
    pluginTr.plugin.id = "org.test.synth";
    pluginTr.plugin.bypass = true;
    pluginTr.midi.length = 3.0;

    // Multi-rack FX chains across Track, RackBus, Send A, Send B, and Master.
    sampleTr.chainSlot(0) =
        makeFilterSlot(false, 1, 1, 0.625, SidechainSource{BusKind::Track, 1, SidechainTap::PreFader, -1});
    sampleTr.chainSlot(1) = makeDelaySlot(EffectType::InsertDelay, true, true, 1,
                                          SidechainSource{BusKind::Track, 3, SidechainTap::PostInsert, 2});

    proj->scenes[3].bus.volume = 91;
    proj->scenes[3].bus.pan = 12;
    proj->scenes[3].bus.sendA = 33;
    proj->scenes[3].bus.sendB = 44;
    proj->scenes[3].bus.mute = false;
    proj->scenes[3].bus.solo = true;
    proj->scenes[3].bus.output = model::OutputAssign::Out78;
    proj->scenes[3].bus.chainSlot(0) =
        makeFilterSlot(false, 2, 0, 0.45, SidechainSource{BusKind::Track, 0, SidechainTap::PostFader, 0});

    proj->sendChainSlot(0) = makeDelaySlot(EffectType::SendDelay, false, true, 1,
                                           SidechainSource{BusKind::Rack, 3, SidechainTap::PostFader, -1});
    proj->sendBChainSlot(0) = makeDelaySlot(EffectType::SendDelay, true, false, 0,
                                            SidechainSource{BusKind::Send, 0, SidechainTap::PostFader, -1});
    proj->masterChainSlot(0) =
        makeMasterCompSlot(false, true, 1, 1, SidechainSource{BusKind::Master, 0, SidechainTap::PostFader, -1});

    // Pattern 0 in scene 0: mutes, solos, cells, and step locks (Revert, Hold, Glide).
    auto& pat = proj->scenes[0].patterns[0];
    pat.length = 12;
    pat.trackMutes[2] = true;
    pat.trackSolos[0] = true;
    pat.cells[0][0] = model::StepCell{model::Trig::Full, 115, -4, 2};
    pat.cells[0][3] = model::StepCell{model::Trig::Half, 80, 5, 0};
    pat.cells[2][1] = model::StepCell{model::Trig::Param, 100, 0, 0};
    pat.setLock(model::StepLock{0, 0, model::LockSlot::Volume, 64.0, model::LockChange::Revert});
    pat.setLock(model::StepLock{0, 0, model::LockSlot::Pitch, 7.0, model::LockChange::Hold});
    pat.setLock(model::StepLock{3, 0, model::LockSlot::Slice, 2.0, model::LockChange::Glide});
    pat.setLock(model::StepLock{3, 0, model::LockSlot::Fx1P1, 0.5, model::LockChange::Revert});
    pat.setLock(model::StepLock{1, 2, model::LockSlot::MidiNote, 67.0, model::LockChange::Revert});

    // Multi-row arrangement (with fixed BPM + rackMask, and "--" BPM fallback).
    proj->arrangement.sections = {
        model::Section{0, 0, 2, 137.5, 0x0009u, {}},
        model::Section{3, 1, 3, std::nullopt, 0u, {}},
    };

    // XY FX state with all booleans true and effect < 16 to avoid ControlMsg::b uint8_t wrap.
    proj->xyFx.effect = 2;
    proj->xyFx.x = 0.25f;
    proj->xyFx.y = 0.75f;
    proj->xyFx.mix = 0.6f;
    proj->xyFx.hold = true;
    proj->xyFx.latch = true;
    proj->xyFx.output = 1;
    proj->xyFx.stripEnabled = true;
    proj->xyFx.bypassed = true;
    proj->xyFx.xParam = 1;
    proj->xyFx.yParam = 3;
    proj->xyFx.release = 250.0f;
    proj->xyFx.reverse = true;
    proj->xyFx.limiter = true;
    proj->xyFx.tracks = 0x000F;
    proj->xyFx.option = 1;
    proj->xyFx.optionIndex = 0;

    return proj;
}
} // namespace

TEST_CASE("cov2.enginesync: installProject covers all track types, FX buses, sidechains, LFO, motion, pattern locks, "
          "arrangement, XY FX, and onBatch",
          "[domain][cov2][enginesync]")
{
    SyncRig rig;
    rig.sync.setQuirkMask(0x5u);
    auto proj = makeRichProject();

    // Verify expected option masks are non-zero for our chosen FX types.
    CHECK(engine::fxbank::settingsOf(proj->scenes[0].tracks[0].chainSlot(0), ::fx::SlotKind::Insert,
                                     rig.engine->fx().types(::fx::SlotKind::Insert))
              .optionMask != 0);
    CHECK(engine::fxbank::settingsOf(proj->sendChainSlot(0), ::fx::SlotKind::Send,
                                     rig.engine->fx().types(::fx::SlotKind::Send))
              .optionMask != 0);
    CHECK(engine::fxbank::settingsOf(proj->masterChainSlot(0), ::fx::SlotKind::Master,
                                     rig.engine->fx().types(::fx::SlotKind::Master))
              .optionMask != 0);

    // First install: without sampleHook_, with onBatch callback, all XY booleans true.
    rig.detachSampleHook();
    int batchCalls = 0;
    rig.sync.installProject(*proj, [&batchCalls]() { ++batchCalls; });
    rig.drainAll();

    CHECK(batchCalls == 1 + base::kScenes + 1);
    CHECK(rig.sync.stats().failed == 0);
    CHECK(rig.sync.stats().params == expectedSendAllParamCount());
    CHECK(rig.sync.stats().scenes == static_cast<std::uint64_t>(base::kScenes));
    CHECK(rig.sync.stats().patterns == static_cast<std::uint64_t>(base::kScenes * base::kPatterns));
    CHECK(rig.sync.stats().motions == static_cast<std::uint64_t>(base::kScenes * base::kPatterns));
    CHECK(rig.sync.stats().arrangements == 1);
    CHECK(rig.sync.stats().samples == 0);
    CHECK(rig.sampleCalls.empty());

    // Observable engine state assertions after rich installProject.
    CHECK(rig.engine->transport().bpm() == Catch::Approx(137.5));
    CHECK(rig.engine->fxScene(0).quirkMask == 0x5u);

    const auto& strip0 = rig.engine->mixer().strip(0, 0);
    CHECK(strip0.volume == 77);
    CHECK(strip0.pan == -15);
    CHECK(strip0.send == 45);
    CHECK(strip0.sendB == 60);
    CHECK(strip0.sendChannel == 1);
    CHECK(strip0.stopSteps);

    const auto& rack3 = rig.engine->mixer().rackBus(3);
    CHECK(rack3.volume == 91);
    CHECK(rack3.pan == 12);
    CHECK(rack3.send == 33);
    CHECK(rack3.sendB == 44);
    CHECK(rack3.solo);
    CHECK(rack3.outAssign == static_cast<std::uint8_t>(model::OutputAssign::Out78));

    CHECK(rig.engine->router().settings(0, 0).type == model::TrackType::Sample);
    CHECK(rig.engine->router().settings(0, 0).triggerMode == model::TriggerMode::Gate);
    CHECK(rig.engine->router().settings(0, 0).chokeGroup == 3);
    CHECK(rig.engine->router().settings(0, 1).type == model::TrackType::Thru);
    CHECK(rig.engine->router().settings(0, 1).input == 3);
    CHECK(rig.engine->router().settings(0, 2).type == model::TrackType::Midi);
    CHECK(rig.engine->router().settings(0, 2).transpose == 5);
    CHECK(rig.engine->router().settings(0, 2).midiNote1 == 64);
    CHECK(rig.engine->router().settings(0, 3).type == model::TrackType::As1);
    CHECK(rig.engine->router().settings(0, 4).type == model::TrackType::Plugin);

    const auto& pb = rig.engine->playback(0, 0);
    CHECK(pb.region.start == 128);
    CHECK(pb.region.loopStart == 256);
    CHECK(pb.region.length == 4096);
    CHECK(pb.region.loop);
    CHECK(pb.region.reverse);
    CHECK(pb.pitchCents == Catch::Approx(-250.0f));
    CHECK(pb.stretch == model::StretchMode::MasterTempo);

    const auto& env = rig.engine->envelope(0, 0);
    CHECK(env.sync);
    CHECK_FALSE(env.velocitySensitive);
    CHECK(env.retrigger);
    CHECK(env.velocity == 110);
    CHECK(env.attackCurve == model::EnvelopeCurve::Curve);
    CHECK(env.releaseCurve == model::EnvelopeCurve::Curve);

    const auto& lfo = rig.engine->lfos().params(0, 0);
    CHECK(lfo.speed == Catch::Approx(42.0f));
    CHECK(lfo.depth == 80);
    CHECK(lfo.phase == 16);
    CHECK(lfo.shape == model::LfoShape::Triangle);
    CHECK(lfo.mode == model::LfoTriggerMode::Free);
    CHECK(lfo.triggerOn == model::LfoTriggerOn::Both);
    CHECK(lfo.sync);
    CHECK(lfo.syncTable == model::lfo::SyncTable::Musical);
    CHECK(lfo.destination == ParamId::TrackVolume);

    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Track, 0, 0}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Track, 0, 1}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 3, {ChainTarget::Rack, 3, 0}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Send, 0, 0}, ::fx::SlotKind::Send);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Send, 1, 0}, ::fx::SlotKind::Send);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Master, 0, 0}, ::fx::SlotKind::Master);

    const auto* pat = rig.engine->sequencer().installed(0, 0);
    REQUIRE(pat != nullptr);
    CHECK(pat->length == 12);
    CHECK(pat->trackMutes == static_cast<std::uint16_t>(1u << 2));
    CHECK(pat->trackSolos == static_cast<std::uint16_t>(1u << 0));
    CHECK(pat->cells[0][0].velocity == 115);
    CHECK(pat->cells[0][0].offset24 == -4);
    CHECK(pat->cells[0][0].retrigCount == 2);
    CHECK(pat->lockOf(pat->cells[0][0]) != nullptr);
    CHECK(pat->lockOf(pat->cells[3][0]) != nullptr);
    CHECK(pat->lockOf(pat->cells[1][2]) != nullptr);

    const auto* mot0 = rig.engine->motion().installed(0, 0);
    const auto* mot1 = rig.engine->motion().installed(0, 1);
    REQUIRE(mot0 != nullptr);
    REQUIRE(mot1 != nullptr);
    CHECK(mot0->lanes.size() == 1);
    CHECK_FALSE(mot0->lanes[0].stepped);
    CHECK(mot1->lanes.size() == 1);
    CHECK(mot1->lanes[0].stepped);
    CHECK(rig.engine->motion().installed(0, 2) == nullptr);

    const auto* plan = rig.engine->arranger().plan();
    REQUIRE(plan != nullptr);
    REQUIRE(plan->count == 2);
    CHECK(plan->rows[0].scene == 0);
    CHECK(plan->rows[0].pattern == 0);
    CHECK(plan->rows[0].repeats == 2);
    CHECK(plan->rows[0].bpm == Catch::Approx(137.5f));
    CHECK(plan->rows[0].rackMask == 0x0009u);
    CHECK(plan->rows[1].scene == 3);
    CHECK(plan->rows[1].pattern == 1);
    CHECK(plan->rows[1].repeats == 3);
    CHECK(plan->rows[1].bpm == Catch::Approx(0.0f));

    const auto& xy = rig.engine->xyFx();
    CHECK(xy.effect() == 2);
    CHECK(xy.x() == Catch::Approx(0.25f));
    CHECK(xy.y() == Catch::Approx(0.75f));
    CHECK(xy.mix() == Catch::Approx(0.6f));
    CHECK(xy.hold());
    CHECK(xy.latch());
    CHECK(xy.output() == 1);
    CHECK(xy.stripEnabled());
    CHECK(xy.bypassed());
    CHECK(xy.xParam() == 1);
    CHECK(xy.yParam() == 3);
    CHECK(xy.releaseMs() == Catch::Approx(250.0f));
    CHECK(xy.reversed());
    CHECK(xy.limiter());
    CHECK(xy.tracks() == 0x000F);
    CHECK(xy.option(2, 0) == 1);

    // Second install: sampleHook_ attached, onBatch active, all XY booleans false, negative/overflow clamp.
    rig.attachSampleHook();
    proj->xyFx.effect = -5;
    proj->xyFx.optionIndex = 99;
    proj->xyFx.option = 2;
    proj->xyFx.hold = false;
    proj->xyFx.latch = false;
    proj->xyFx.stripEnabled = false;
    proj->xyFx.bypassed = false;
    proj->xyFx.reverse = false;
    proj->xyFx.limiter = false;
    proj->xyFx.mix = 0.0f;
    proj->xyFx.release = 0.0f;
    int batchCallsWithSamples = 0;
    const auto before = rig.sync.stats();
    rig.sync.installProject(*proj, [&batchCallsWithSamples]() { ++batchCallsWithSamples; });
    rig.drainAll();

    CHECK(batchCallsWithSamples == 1 + base::kScenes + base::kScenes + 1);
    CHECK(rig.sync.stats().samples == before.samples + static_cast<std::uint64_t>(base::kScenes * base::kTracks));
    CHECK(rig.sampleCalls.size() == static_cast<std::size_t>(base::kScenes * base::kTracks));
    CHECK(rig.sampleCalls.front() == std::pair<int, int>{0, 0});
    CHECK(rig.sampleCalls.back() == std::pair<int, int>{base::kScenes - 1, base::kTracks - 1});

    CHECK(xy.effect() == 0);
    CHECK(xy.option(0, engine::fxbank::XyFx::kOptions - 1) == 2);
    CHECK_FALSE(xy.hold());
    CHECK_FALSE(xy.latch());
    CHECK_FALSE(xy.stripEnabled());
    CHECK_FALSE(xy.bypassed());
    CHECK_FALSE(xy.reversed());
    CHECK_FALSE(xy.limiter());
    CHECK(xy.mix() == Catch::Approx(0.0f));
    CHECK(xy.releaseMs() == Catch::Approx(0.0f));
}

TEST_CASE("cov2.enginesync: sendParam handles lock-only, mismatched scope, valid params, and queue-full failure",
          "[domain][cov2][enginesync]")
{
    SyncRig rig;
    auto proj = model::newProject();
    REQUIRE(params::set(*proj, ParamId::ProjectTempo, base::Scope::project(), 148.0));
    REQUIRE(params::set(*proj, ParamId::SceneColour, sceneScope(2), 7.0));

    const auto beforeQueued = rig.bridge.queuedApprox();
    rig.sync.sendParam(*proj, ParamChange{ParamId::SliceNumber, trackScope(0, 0)});
    CHECK(rig.sync.stats().params == 0);
    CHECK(rig.sync.stats().failed == 0);
    CHECK(rig.bridge.queuedApprox() == beforeQueued);

    // Mismatched scope: Track-scoped parameter queried with Project scope.
    rig.sync.sendParam(*proj, ParamChange{ParamId::TrackVolume, base::Scope::project()});
    CHECK(rig.sync.stats().params == 0);
    CHECK(rig.sync.stats().failed == 0);
    CHECK(rig.bridge.queuedApprox() == beforeQueued);

    rig.sync.sendParam(*proj, ParamChange{ParamId::ProjectTempo, base::Scope::project()});
    rig.sync.sendParam(*proj, ParamChange{ParamId::SceneColour, sceneScope(2)});
    CHECK(rig.sync.stats().params == 2);
    CHECK(rig.sync.stats().failed == 0);
    rig.drainAll();
    CHECK(rig.engine->transport().bpm() == Catch::Approx(148.0));

    // Queue-full failure increments failed without incrementing params.
    REQUIRE(rig.fillQueue() > 0);
    rig.sync.sendParam(*proj, ParamChange{ParamId::ProjectTempo, base::Scope::project()});
    CHECK(rig.sync.stats().params == 2);
    CHECK(rig.sync.stats().failed == 1);
    rig.drainAll();
}

TEST_CASE("cov2.enginesync: syncFxSlot and syncFxSidechain cover all buses, invalid addresses, and queue-full paths",
          "[domain][cov2][enginesync]")
{
    SyncRig rig;
    auto proj = makeRichProject();

    // Off slots: one unbypassed, one bypassed.
    proj->scenes[1].tracks[2].chainSlot(0).type = EffectType::Off;
    proj->scenes[1].tracks[2].chainSlot(0).bypass = false;
    proj->scenes[1].tracks[2].chainSlot(0).sidechain = SidechainSource{BusKind::Track, 4, SidechainTap::PreFader, -1};
    proj->scenes[1].tracks[2].chainSlot(1).type = EffectType::Off;
    proj->scenes[1].tracks[2].chainSlot(1).bypass = true;

    // Invalid scene and invalid ChainAddress checks return false without bumping failed.
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, -1, {ChainTarget::Track, 0, 0}));
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, base::kScenes, {ChainTarget::Track, 0, 0}));
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Track, base::kTracks, 0}));
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Track, 0, base::kTrackChainMax}));
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Rack, base::kRackBuses, 0}));
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Send, base::kSendBuses, 0}));
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Master, 1, 0}));
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Master, 0, base::kMasterChainMax}));

    CHECK_FALSE(rig.sync.syncFxSidechain(*proj, -1, {ChainTarget::Track, 0, 0}));
    CHECK_FALSE(rig.sync.syncFxSidechain(*proj, base::kScenes, {ChainTarget::Track, 0, 0}));
    CHECK_FALSE(rig.sync.syncFxSidechain(*proj, 0, {ChainTarget::Track, base::kTracks, 0}));
    CHECK(rig.sync.stats().failed == 0);

    // Valid Track (active with options, bypassed delay, Off unbypassed, Off bypassed).
    REQUIRE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Track, 0, 0}));
    REQUIRE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Track, 0, 1}));
    REQUIRE(rig.sync.syncFxSlot(*proj, 1, {ChainTarget::Track, 2, 0}));
    REQUIRE(rig.sync.syncFxSlot(*proj, 1, {ChainTarget::Track, 2, 1}));

    // Valid Rack with negative scene (resolvedSyncScene picks busIndex & (kRacks - 1)).
    REQUIRE(rig.sync.syncFxSlot(*proj, -1, {ChainTarget::Rack, 3, 0}));

    // Valid Send A/B and Master with negative, valid, and out-of-range caller scene.
    REQUIRE(rig.sync.syncFxSlot(*proj, -1, {ChainTarget::Send, 0, 0}));
    REQUIRE(rig.sync.syncFxSlot(*proj, 5, {ChainTarget::Send, 1, 0}));
    REQUIRE(rig.sync.syncFxSlot(*proj, 20, {ChainTarget::Send, 0, 0}));
    REQUIRE(rig.sync.syncFxSlot(*proj, -1, {ChainTarget::Master, 0, 0}));
    REQUIRE(rig.sync.syncFxSlot(*proj, 7, {ChainTarget::Master, 0, 0}));
    REQUIRE(rig.sync.syncFxSlot(*proj, 20, {ChainTarget::Master, 0, 0}));
    rig.drainAll();

    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Track, 0, 0}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Track, 0, 1}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 1, {ChainTarget::Track, 2, 0}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 1, {ChainTarget::Track, 2, 1}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 3, {ChainTarget::Rack, 3, 0}, ::fx::SlotKind::Insert);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Send, 0, 0}, ::fx::SlotKind::Send);
    rig.verifyFxSlotMatchesModel(*proj, 5, {ChainTarget::Send, 1, 0}, ::fx::SlotKind::Send);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Master, 0, 0}, ::fx::SlotKind::Master);
    rig.verifyFxSlotMatchesModel(*proj, 7, {ChainTarget::Master, 0, 0}, ::fx::SlotKind::Master);

    // syncFxSidechain across Track, Rack (with scene=-1), Send, and Master.
    const SidechainSource newTrackSc{BusKind::Track, 5, SidechainTap::PostInsert, 1};
    proj->scenes[0].tracks[0].chainSlot(0).sidechain = newTrackSc;
    REQUIRE(rig.sync.syncFxSidechain(*proj, 0, {ChainTarget::Track, 0, 0}));
    const SidechainSource newRackSc{BusKind::Track, 2, SidechainTap::PreFader, 0};
    proj->scenes[3].bus.chainSlot(0).sidechain = newRackSc;
    REQUIRE(rig.sync.syncFxSidechain(*proj, -1, {ChainTarget::Rack, 3, 0}));
    const SidechainSource newSendSc{BusKind::Rack, 1, SidechainTap::PostFader, -1};
    proj->sendChainSlot(0).sidechain = newSendSc;
    REQUIRE(rig.sync.syncFxSidechain(*proj, 20, {ChainTarget::Send, 0, 0}));
    const SidechainSource newMasterSc{BusKind::Send, 1, SidechainTap::PostFader, -1};
    proj->masterChainSlot(0).sidechain = newMasterSc;
    REQUIRE(rig.sync.syncFxSidechain(*proj, -1, {ChainTarget::Master, 0, 0}));
    rig.drainAll();

    CHECK(rig.engine->fxScene(0)
              .slot[static_cast<std::size_t>(domain::toGlobalFxSlot({ChainTarget::Track, 0, 0}))]
              .sidechain == newTrackSc);
    CHECK(rig.engine->fxScene(3)
              .slot[static_cast<std::size_t>(domain::toGlobalFxSlot({ChainTarget::Rack, 3, 0}))]
              .sidechain == newRackSc);
    CHECK(rig.engine->fxScene(0)
              .slot[static_cast<std::size_t>(domain::toGlobalFxSlot({ChainTarget::Send, 0, 0}))]
              .sidechain == newSendSc);
    CHECK(rig.engine->fxScene(0)
              .slot[static_cast<std::size_t>(domain::toGlobalFxSlot({ChainTarget::Master, 0, 0}))]
              .sidechain == newMasterSc);

    // Queue completely full: syncFxSlot and syncFxSidechain return false and increment stats().failed.
    REQUIRE(rig.fillQueue() > 0);
    const auto failedBefore = rig.sync.stats().failed;
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Track, 0, 0}));
    CHECK(rig.sync.stats().failed == failedBefore + 1);
    CHECK_FALSE(rig.sync.syncFxSidechain(*proj, 0, {ChainTarget::Track, 0, 0}));
    CHECK(rig.sync.stats().failed == failedBefore + 2);

    // Partial queue-full: free >= 2 slots via 1 block, refill all but 1 slot so Type posts and later posts fail.
    const auto appliedBefore = rig.bridge.applied();
    runBlocks(*rig.engine, 1);
    const auto drained = rig.bridge.applied() - appliedBefore;
    REQUIRE(drained >= 2);
    for (std::uint64_t i = 0; i + 1 < drained; ++i)
    {
        REQUIRE(rig.bridge.control(ControlId::Shift, 0.0f, false));
    }
    CHECK_FALSE(rig.sync.syncFxSlot(*proj, 0, {ChainTarget::Track, 0, 0}));
    CHECK(rig.sync.stats().failed == failedBefore + 3);
    rig.drainAll();
}

TEST_CASE("cov2.enginesync: syncGlobalFx syncs Send A/B, Master, all XY FX booleans, scene fallback, and queue full",
          "[domain][cov2][enginesync]")
{
    SyncRig rig;
    auto proj = makeRichProject();

    // Negative currentScene falls back to 0.
    proj->settings.currentScene = -3;
    proj->xyFx.effect = 3;
    proj->xyFx.optionIndex = 0;
    proj->xyFx.option = 1;
    REQUIRE(rig.sync.syncGlobalFx(*proj));
    rig.drainAll();

    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Send, 0, 0}, ::fx::SlotKind::Send);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Send, 1, 0}, ::fx::SlotKind::Send);
    rig.verifyFxSlotMatchesModel(*proj, 0, {ChainTarget::Master, 0, 0}, ::fx::SlotKind::Master);
    CHECK(rig.engine->xyFx().effect() == 3);
    CHECK(rig.engine->xyFx().hold());
    CHECK(rig.engine->xyFx().latch());
    CHECK(rig.engine->xyFx().stripEnabled());
    CHECK(rig.engine->xyFx().bypassed());
    CHECK(rig.engine->xyFx().reversed());
    CHECK(rig.engine->xyFx().limiter());
    CHECK(rig.engine->xyFx().option(3, 0) == 1);

    // Out-of-range high currentScene falls back to 0; all booleans false; effect clamped at upper bound.
    // Note: ControlMsg::b is uint8_t, so effect >= 16 truncates option slot index (documented src finding).
    proj->settings.currentScene = base::kScenes + 5;
    proj->xyFx.effect = 99;
    proj->xyFx.optionIndex = -4;
    proj->xyFx.hold = false;
    proj->xyFx.latch = false;
    proj->xyFx.stripEnabled = false;
    proj->xyFx.bypassed = false;
    proj->xyFx.reverse = false;
    proj->xyFx.limiter = false;
    REQUIRE(rig.sync.syncGlobalFx(*proj));
    rig.drainAll();

    CHECK(rig.engine->xyFx().effect() == engine::fxbank::kXyFxCount - 1);
    CHECK_FALSE(rig.engine->xyFx().hold());
    CHECK_FALSE(rig.engine->xyFx().latch());
    CHECK_FALSE(rig.engine->xyFx().stripEnabled());
    CHECK_FALSE(rig.engine->xyFx().bypassed());
    CHECK_FALSE(rig.engine->xyFx().reversed());
    CHECK_FALSE(rig.engine->xyFx().limiter());

    // Valid currentScene path.
    proj->settings.currentScene = 4;
    proj->xyFx.effect = 1;
    proj->xyFx.optionIndex = 1;
    proj->xyFx.option = 0;
    REQUIRE(rig.sync.syncGlobalFx(*proj));
    rig.drainAll();
    CHECK(rig.engine->xyFx().effect() == 1);
    CHECK(rig.engine->xyFx().option(1, 1) == 0);

    // Queue-full returns false and accumulates failed counts.
    REQUIRE(rig.fillQueue() > 0);
    const auto failedBefore = rig.sync.stats().failed;
    CHECK_FALSE(rig.sync.syncGlobalFx(*proj));
    CHECK(rig.sync.stats().failed > failedBefore);
    rig.drainAll();
}

TEST_CASE("cov2.enginesync: installScene, installPattern, installMotion, and installArrangement handle queue full",
          "[domain][cov2][enginesync]")
{
    SyncRig rig;
    auto proj = makeRichProject();
    REQUIRE(rig.fillQueue() > 0);

    const auto before = rig.sync.stats();
    rig.sync.installScene(*proj, 0);
    CHECK(rig.sync.stats().scenes == before.scenes);
    CHECK(rig.sync.stats().failed == before.failed + 1);

    rig.sync.installPattern(*proj, 0, 0);
    CHECK(rig.sync.stats().patterns == before.patterns);
    CHECK(rig.sync.stats().failed == before.failed + 2);

    rig.sync.installMotion(*proj, 0);
    CHECK(rig.sync.stats().motions == before.motions);
    CHECK(rig.sync.stats().failed == before.failed + 2 + static_cast<std::uint64_t>(base::kPatterns));

    rig.sync.installArrangement(*proj);
    CHECK(rig.sync.stats().arrangements == before.arrangements);
    CHECK(rig.sync.stats().failed == before.failed + 3 + static_cast<std::uint64_t>(base::kPatterns));

    rig.drainAll();
}

TEST_CASE("cov2.enginesync: apply covers Structure::Project early return and every param/structural branch",
          "[domain][cov2][enginesync]")
{
    SyncRig rig;
    rig.attachSampleHook();
    auto proj = makeRichProject();

    // 1. Structure::Project short-circuits and covers every other entry in the ChangeSet.
    {
        ChangeSet cs;
        cs.add(ParamChange{ParamId::ProjectTempo, base::Scope::project()});
        cs.add(StructuralChange{Structure::Arrangement, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::Scene, sceneScope(1), {}});
        cs.add(StructuralChange{Structure::Project, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::Sample, base::Scope::project(), {}});
        rig.sync.apply(cs, *proj);
        rig.drainAll();

        CHECK(rig.sync.stats().failed == 0);
        CHECK(rig.sync.stats().params == expectedSendAllParamCount());
        CHECK(rig.sync.stats().scenes == static_cast<std::uint64_t>(base::kScenes));
        CHECK(rig.sync.stats().patterns == static_cast<std::uint64_t>(base::kScenes * base::kPatterns));
        CHECK(rig.sync.stats().motions == static_cast<std::uint64_t>(base::kScenes * base::kPatterns));
        CHECK(rig.sync.stats().arrangements == 1);
        CHECK(rig.sync.stats().samples == static_cast<std::uint64_t>(base::kScenes * base::kTracks));
    }

    // 2. No-op structural kinds (Name, Ribbon, MidiSettings, MidiLearn) + kLockOnly & invalid-scope param.
    {
        rig.sampleCalls.clear();
        const auto before = rig.sync.stats();
        const auto queuedBefore = rig.bridge.queuedApprox();
        ChangeSet cs;
        cs.add(ParamChange{ParamId::SliceNumber, trackScope(0, 0)});
        cs.add(ParamChange{ParamId::TrackVolume, base::Scope::project()});
        cs.add(StructuralChange{Structure::Name, sceneScope(0), {}});
        cs.add(StructuralChange{Structure::Ribbon, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::MidiSettings, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::MidiLearn, base::Scope::project(), {}});
        rig.sync.apply(cs, *proj);

        CHECK(rig.bridge.queuedApprox() == queuedBefore);
        CHECK(rig.sync.stats().params == before.params);
        CHECK(rig.sync.stats().scenes == before.scenes);
        CHECK(rig.sync.stats().patterns == before.patterns);
        CHECK(rig.sync.stats().motions == before.motions);
        CHECK(rig.sync.stats().arrangements == before.arrangements);
        CHECK(rig.sync.stats().samples == before.samples);
        CHECK(rig.sampleCalls.empty());
    }

    // 3. Structure::Scene (valid & invalid scope).
    {
        rig.sampleCalls.clear();
        const auto before = rig.sync.stats();
        ChangeSet cs;
        cs.add(StructuralChange{Structure::Scene, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::Scene, sceneScope(2), {}});
        cs.add(StructuralChange{Structure::Scene, sceneScope(2), {}}); // deduplicated
        rig.sync.apply(cs, *proj);
        rig.drainAll();

        CHECK(rig.sync.stats().scenes == before.scenes + 1);
        CHECK(rig.sync.stats().patterns == before.patterns + static_cast<std::uint64_t>(base::kPatterns));
        CHECK(rig.sync.stats().motions == before.motions + static_cast<std::uint64_t>(base::kPatterns));
        CHECK(rig.sync.stats().samples == before.samples + static_cast<std::uint64_t>(base::kTracks));
        CHECK(rig.sampleCalls.size() == static_cast<std::size_t>(base::kTracks));
    }

    // 4. Structure::RackBus clamping (both extremes), invalid scope, suppression by Structure::Scene, and queue full.
    {
        auto& bus1 = proj->scenes[1].bus;
        bus1.volume = -5;
        bus1.sendA = 200;
        bus1.sendB = -10;
        bus1.pan = -90;
        bus1.mute = true;
        bus1.solo = true;
        bus1.output = model::OutputAssign::Out78;

        auto& bus2 = proj->scenes[2].bus;
        bus2.volume = 250;
        bus2.sendA = -1;
        bus2.sendB = 200;
        bus2.pan = 90;
        bus2.mute = false;
        bus2.solo = false;
        bus2.output = model::OutputAssign::Mono3;

        const auto before = rig.sync.stats();
        ChangeSet cs;
        cs.add(StructuralChange{Structure::RackBus, base::Scope::project(), {}}); // s < 0: ignored
        cs.add(StructuralChange{Structure::RackBus, sceneScope(1), {}});
        cs.add(StructuralChange{Structure::RackBus, sceneScope(2), {}});
        cs.add(StructuralChange{Structure::RackBus, sceneScope(3), {}});
        cs.add(StructuralChange{Structure::Scene, sceneScope(3), {}}); // suppresses RackBus message for scene 3
        rig.sync.apply(cs, *proj);
        rig.drainAll();

        CHECK(rig.sync.stats().params == before.params + 2);
        CHECK(rig.sync.stats().scenes == before.scenes + 1);
        const auto& applied1 = rig.engine->mixer().rackBus(1);
        CHECK(applied1.volume == 0);
        CHECK(applied1.send == 127);
        CHECK(applied1.sendB == 0);
        CHECK(applied1.pan == -64);
        CHECK(applied1.mute);
        CHECK(applied1.solo);
        CHECK(applied1.outAssign == static_cast<std::uint8_t>(model::OutputAssign::Out78));
        const auto& applied2 = rig.engine->mixer().rackBus(2);
        CHECK(applied2.volume == 127);
        CHECK(applied2.send == 0);
        CHECK(applied2.sendB == 127);
        CHECK(applied2.pan == 64);
        CHECK_FALSE(applied2.mute);
        CHECK_FALSE(applied2.solo);
        CHECK(applied2.outAssign == static_cast<std::uint8_t>(model::OutputAssign::Mono3));

        // Queue full on Structure::RackBus increments failed.
        REQUIRE(rig.fillQueue() > 0);
        const auto beforeFail = rig.sync.stats();
        ChangeSet failCs;
        failCs.add(StructuralChange{Structure::RackBus, sceneScope(1), {}});
        rig.sync.apply(failCs, *proj);
        CHECK(rig.sync.stats().params == beforeFail.params);
        CHECK(rig.sync.stats().failed == beforeFail.failed + 1);
        rig.drainAll();
    }

    // 5. Structure::Track (track scope, scene scope without track, project scope, deduplicated).
    {
        rig.sampleCalls.clear();
        const auto before = rig.sync.stats();
        ChangeSet cs;
        cs.add(StructuralChange{Structure::Track, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::Track, trackScope(1, 4), {}});
        cs.add(StructuralChange{Structure::Track, trackScope(1, 4), {}});
        cs.add(StructuralChange{Structure::Track, sceneScope(2), {}});
        rig.sync.apply(cs, *proj);
        rig.drainAll();

        CHECK(rig.sync.stats().scenes == before.scenes + 2);
        CHECK(rig.sync.stats().samples == before.samples + 1);
        REQUIRE(rig.sampleCalls.size() == 1);
        CHECK(rig.sampleCalls[0] == std::pair<int, int>{1, 4});
    }

    // 6. Structure::Effect & Structure::Afs (scene scope vs project scope).
    {
        const auto before = rig.sync.stats();
        ChangeSet sceneCs;
        sceneCs.add(StructuralChange{Structure::Effect, sceneScope(5), {}});
        sceneCs.add(StructuralChange{Structure::Afs, sceneScope(5), {}});
        rig.sync.apply(sceneCs, *proj);
        CHECK(rig.sync.stats().scenes == before.scenes + 1);

        ChangeSet projEffectCs;
        projEffectCs.add(StructuralChange{Structure::Effect, base::Scope::project(), {}});
        rig.sync.apply(projEffectCs, *proj);
        CHECK(rig.sync.stats().scenes == before.scenes + 1 + static_cast<std::uint64_t>(base::kScenes));

        ChangeSet projAfsCs;
        projAfsCs.add(StructuralChange{Structure::Afs, base::Scope::project(), {}});
        rig.sync.apply(projAfsCs, *proj);
        CHECK(rig.sync.stats().scenes == before.scenes + 1 + 2 * static_cast<std::uint64_t>(base::kScenes));
        rig.drainAll();
    }

    // 7. Structure::LfoTarget and Structure::TrackPattern (valid & project scope).
    {
        const auto before = rig.sync.stats();
        ChangeSet cs;
        cs.add(StructuralChange{Structure::LfoTarget, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::TrackPattern, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::LfoTarget, trackScope(4, 0), {}});
        cs.add(StructuralChange{Structure::TrackPattern, trackScope(6, 1), {}});
        rig.sync.apply(cs, *proj);
        rig.drainAll();

        CHECK(rig.sync.stats().scenes == before.scenes + 2);
    }

    // 8. Structure::Pattern (fallthrough), Structure::Cells, Structure::Locks (valid, invalid, dedup).
    {
        const auto before = rig.sync.stats();
        ChangeSet cs;
        cs.add(StructuralChange{Structure::Pattern, base::Scope::project(), base::PatternIndex{2}});
        cs.add(StructuralChange{Structure::Pattern, sceneScope(3), {}}); // invalid pattern
        cs.add(StructuralChange{Structure::Pattern, sceneScope(3), base::PatternIndex{7}});
        cs.add(StructuralChange{Structure::Pattern, sceneScope(3), base::PatternIndex{7}}); // dedup
        cs.add(StructuralChange{Structure::Cells, sceneScope(3), base::PatternIndex{7}});   // dedup with Pattern
        cs.add(StructuralChange{Structure::Cells, sceneScope(2), base::PatternIndex{5}});
        cs.add(StructuralChange{Structure::Cells, base::Scope::project(), base::PatternIndex{1}});
        cs.add(StructuralChange{Structure::Locks, sceneScope(2), {}}); // invalid pattern
        cs.add(StructuralChange{Structure::Locks, sceneScope(2), base::PatternIndex{6}});
        rig.sync.apply(cs, *proj);
        rig.drainAll();

        CHECK(rig.sync.stats().scenes == before.scenes + 1);
        CHECK(rig.sync.stats().patterns == before.patterns + 3);
    }

    // 9. Structure::Motion (valid & project scope) and Structure::Arrangement.
    {
        const auto before = rig.sync.stats();
        ChangeSet cs;
        cs.add(StructuralChange{Structure::Motion, base::Scope::project(), {}});
        cs.add(StructuralChange{Structure::Motion, sceneScope(7), {}});
        cs.add(StructuralChange{Structure::Arrangement, base::Scope::project(), {}});
        rig.sync.apply(cs, *proj);
        rig.drainAll();

        CHECK(rig.sync.stats().scenes == before.scenes);
        CHECK(rig.sync.stats().motions == before.motions + static_cast<std::uint64_t>(base::kPatterns));
        CHECK(rig.sync.stats().arrangements == before.arrangements + 1);
    }

    // 10. Structure::Sample (project scope, scene scope, track scope, and sampleHook_ cleared).
    {
        rig.sampleCalls.clear();
        const auto before = rig.sync.stats();
        ChangeSet singleCs;
        singleCs.add(StructuralChange{Structure::Sample, trackScope(4, 9), {}});
        rig.sync.apply(singleCs, *proj);
        CHECK(rig.sync.stats().samples == before.samples + 1);
        REQUIRE(rig.sampleCalls.size() == 1);
        CHECK(rig.sampleCalls[0] == std::pair<int, int>{4, 9});

        rig.sampleCalls.clear();
        ChangeSet sceneCs;
        sceneCs.add(StructuralChange{Structure::Sample, sceneScope(4), {}});
        rig.sync.apply(sceneCs, *proj);
        CHECK(rig.sync.stats().samples == before.samples + 1 + static_cast<std::uint64_t>(base::kTracks));
        CHECK(rig.sampleCalls.size() == static_cast<std::size_t>(base::kTracks));

        rig.sampleCalls.clear();
        ChangeSet projCs;
        projCs.add(StructuralChange{Structure::Sample, base::Scope::project(), {}});
        rig.sync.apply(projCs, *proj);
        CHECK(rig.sync.stats().samples ==
              before.samples + 1 + static_cast<std::uint64_t>(base::kTracks + base::kScenes * base::kTracks));
        CHECK(rig.sampleCalls.size() == static_cast<std::size_t>(base::kScenes * base::kTracks));

        rig.detachSampleHook();
        const auto beforeNoHook = rig.sync.stats().samples;
        rig.sync.apply(projCs, *proj);
        CHECK(rig.sync.stats().samples == beforeNoHook);
    }
}
