// PR-B3D Pass 2 QA (Engine): LFO 4-target bipolar ModMatrix, duplicate summing, SendAmountB (StripMod::SendB),
// Fx3P1..P6 (FxSlotBank::setSlotModulation), CLAP StripPlugMod active/release, LockSlot::LfoDepth scaling,
// legacy single-target compatibility, XY FX targetRack routing + BOMB #1, and Two-Layer Ribbon/MotionPlayer
// bus-level modulation without held pads or 16x track duplication.
#include "FxBankTestUtil.h"
#include "MixerTestUtil.h"
#include "NoteRig.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/XyFx.h"
#include "engine/mix/Mixer.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/mod/Ribbon.h"
#include "model/LfoLaw.h"
#include "model/Scene.h"
#include "model/Track.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

using engine::fxbank::FxSlotBank;
using engine::fxbank::insertSlot;
using engine::fxbank::rackSlot;
using engine::fxbank::sendASlot;
using engine::fxbank::sendBSlot;
using engine::mod::LfoParams;
using engine::mod::LfoStage;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::MotionSet;
using engine::mod::TrackModSink;
using params::ParamId;

namespace
{
engine::BlockContext makeCtx(bool startedThisBlock = false)
{
    engine::BlockContext c{};
    c.sampleRate = 44100.0;
    c.frames = engine::kBlockFrames;
    c.bpm = 120.0;
    c.startedThisBlock = startedThisBlock;
    c.playing = startedThisBlock;
    return c;
}

template <class Pred>
void advanceUntil(LfoStage& stage, ModMatrix& matrix, int scene, int track, Pred pred, int maxBlocks = 40)
{
    for (int i = 0; i < maxBlocks && ! pred(stage.lfo(track).value()); ++i)
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, scene, {}, matrix);
    }
}

struct RecordingSink final : public engine::mod::ParamStateSink
{
    int calls = 0;
    bool modulate(int, params::ParamId, const engine::mod::ModValue&) noexcept override
    {
        ++calls;
        return true;
    }
    void release(int, params::ParamId) noexcept override { ++calls; }
};

struct ScalingInsert final : public engine::mix::BusInsert
{
    float gain = 1.0f;
    int calls = 0;
    void process(float* l, float* r) noexcept override
    {
        ++calls;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            l[i] *= gain;
            r[i] *= gain;
        }
    }
};

float peakAbs(const float* data, int n)
{
    float p = 0.0f;
    for (int i = 0; i < n; ++i)
        p = std::max(p, std::abs(data[i]));
    return p;
}

model::LfoTarget mkTarget(const char* dest, int depth, int fxUnit = 0, std::uint32_t clapParamId = 0)
{
    model::LfoTarget t;
    t.destination = dest;
    t.depth = static_cast<std::int8_t>(depth);
    t.fxUnit = static_cast<std::uint8_t>(fxUnit);
    t.clapParamId = clapParamId;
    return t;
}

model::Lfo mkLfo(std::initializer_list<model::LfoTarget> targets)
{
    model::Lfo l;
    l.shape = model::LfoShape::SawDown;
    l.speed = 127.0;
    l.triggerMode = model::LfoTriggerMode::Free;
    l.sync = false;
    l.bypass = false;
    int i = 0;
    for (const auto& t : targets)
        if (i < model::kLfoTargets)
            l.targets[static_cast<std::size_t>(i++)] = t;
    return l;
}

struct PlugRecorder
{
    struct Ev
    {
        engine::mod::StripPlugMod mod;
        int slot = 0;
        int track = 0;
    };
    std::array<Ev, 8> trackEv{};
    int trackCount = 0;
    std::array<Ev, 8> fxEv{};
    int fxCount = 0;

    static void pushTrack(void* user, int, int track, const engine::mod::StripPlugMod& ev) noexcept
    {
        auto& self = *static_cast<PlugRecorder*>(user);
        if (self.trackCount < static_cast<int>(self.trackEv.size()))
            self.trackEv[static_cast<std::size_t>(self.trackCount++)] = {ev, 0, track};
    }
    static void pushFx(void* user, int slot, const engine::mod::StripPlugMod& ev) noexcept
    {
        auto& self = *static_cast<PlugRecorder*>(user);
        if (self.fxCount < static_cast<int>(self.fxEv.size()))
            self.fxEv[static_cast<std::size_t>(self.fxCount++)] = {ev, slot, 0};
    }
    void reset()
    {
        trackCount = 0;
        fxCount = 0;
    }
};

engine::mod::RibbonItem ribbonItem(ParamId id)
{
    engine::mod::RibbonItem it;
    it.target = id;
    it.bottom01 = 0.0f;
    it.top01 = 1.0f;
    it.plugKind = engine::mod::RibbonPlugKind::Catalogue;
    return it;
}

int gainTestType(const FxSlotBank& bank, fx::SlotKind kind)
{
    return fx::typeIndexOf(bank.types(kind), "gainTest");
}

struct MotionDeleter
{
    void operator()(const MotionSet* s) const noexcept { engine::mod::destroyMotion(s); }
};
using MotionPtr = std::unique_ptr<const MotionSet, MotionDeleter>;

model::MotionLane motionLane(const char* key, int pattern)
{
    const auto* spec = params::find(key);
    REQUIRE(spec != nullptr);
    model::MotionLane lane;
    lane.param = key;
    lane.pattern = pattern;
    lane.points.push_back({0.0, spec->minValue, {}});
    lane.points.push_back({8.0, spec->maxValue, {}});
    return lane;
}
} // namespace

TEST_CASE("b3d.lfo 4 simultaneous bipolar targets", "[engine][lfo][b3d]")
{
    const auto l = mkLfo({mkTarget("track.volume", 100), mkTarget("track.pan", -75), mkTarget("send.amountB", 50),
                          mkTarget("fx3.p1", -100)});
    const auto p = LfoParams::fromModel(l);
    CHECK(p.targets[0].dest == ParamId::TrackVolume);
    CHECK(p.targets[1].dest == ParamId::TrackPan);
    CHECK(p.targets[2].dest == ParamId::SendAmountB);
    CHECK(p.targets[3].dest == ParamId::Fx3P1);
    CHECK(p.targets[0].depth == 100);
    CHECK(p.targets[1].depth == -75);
    CHECK(p.targets[2].depth == 50);
    CHECK(p.targets[3].depth == -100);

    LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix matrix;
    matrix.prepare();
    stage.setParams(0, 0, p);

    {
        const auto ctx = makeCtx(true);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    CHECK(stage.activeLfosMask() == 1u);
    CHECK(matrix.activeDestinations(0) == 4);
    const float vPos = stage.lfo(0).value();
    REQUIRE(vPos > 0.0f);
    CHECK(stage.targetAmount(0, 0) == Catch::Approx(vPos * 1.0f));
    CHECK(stage.targetAmount(0, 1) == Catch::Approx(vPos * -0.75f));
    CHECK(stage.targetAmount(0, 2) == Catch::Approx(vPos * 0.5f));
    CHECK(stage.targetAmount(0, 3) == Catch::Approx(vPos * -1.0f));
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Lfo) == Catch::Approx(vPos * 1.0f));
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::Lfo) == Catch::Approx(vPos * -0.75f));
    CHECK(matrix.contribution(0, ParamId::SendAmountB, ModSource::Lfo) == Catch::Approx(vPos * 0.5f));
    CHECK(matrix.contribution(0, ParamId::Fx3P1, ModSource::Lfo) == Catch::Approx(vPos * -1.0f));
    CHECK(stage.appliedDestination(0) == ParamId::TrackVolume);
    CHECK(stage.amount(0) == Catch::Approx(stage.targetAmount(0, 0)));

    advanceUntil(stage, matrix, 0, 0, [](float v) { return v < -0.25f; });
    REQUIRE(stage.lfo(0).value() < -0.25f);
    const float vNeg = stage.lfo(0).value();
    CHECK(stage.targetAmount(0, 0) == Catch::Approx(vNeg * 1.0f));
    CHECK(stage.targetAmount(0, 1) == Catch::Approx(vNeg * -0.75f));
    CHECK(stage.targetAmount(0, 2) == Catch::Approx(vNeg * 0.5f));
    CHECK(stage.targetAmount(0, 3) == Catch::Approx(vNeg * -1.0f));

    auto bypassed = p;
    bypassed.bypass = true;
    stage.setParams(0, 0, bypassed);
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    CHECK(stage.activeLfosMask() == 0u);
    CHECK(matrix.activeDestinations(0) == 0);
}

TEST_CASE("b3d.lfo duplicate destinations sum safely", "[engine][lfo][b3d]")
{
    auto rig = notetest::makeRig();
    rig->mixer.setStrip(0, 2, mixertest::strip(100, 0, 0), 0);
    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    FxSlotBank bank;
    banktest::build(bank);
    LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix matrix;
    matrix.prepare();

    const auto l = mkLfo({mkTarget("track.volume", 120, 7), mkTarget("track.volume", 100),
                          mkTarget("track.volume", 100), mkTarget("track.volume", 100)});
    const auto p = LfoParams::fromModel(l);
    CHECK(p.targets[0].depth == 100);
    CHECK(p.targets[0].fxUnit == static_cast<std::uint8_t>(base::kTrackChainMax - 1));

    stage.setParams(0, 2, p);
    {
        const auto ctx = makeCtx(true);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    advanceUntil(stage, matrix, 0, 2, [](float x) { return x > 0.25f; });
    REQUIRE(stage.lfo(2).value() > 0.25f);
    float v = stage.lfo(2).value();
    matrix.applyBlock(bank, sink);
    CHECK(matrix.activeDestinations(2) == 1);
    const float posSum = matrix.value(2, ParamId::TrackVolume).offset01;
    CHECK(std::isfinite(posSum));
    CHECK(posSum == Catch::Approx(4.0f * v));
    CHECK(matrix.value(2, ParamId::TrackVolume).apply(0.5f) == 1.0f);
    CHECK(rig->mixer.applied(2).volume == 127);

    const auto lNeg = mkLfo({mkTarget("track.volume", -100), mkTarget("track.volume", -100),
                             mkTarget("track.volume", -100), mkTarget("track.volume", -100)});
    stage.setParams(0, 2, LfoParams::fromModel(lNeg));
    {
        const auto ctx = makeCtx(true);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    advanceUntil(stage, matrix, 0, 2, [](float x) { return x > 0.25f; });
    REQUIRE(stage.lfo(2).value() > 0.25f);
    v = stage.lfo(2).value();
    matrix.applyBlock(bank, sink);
    const float negSum = matrix.value(2, ParamId::TrackVolume).offset01;
    CHECK(std::isfinite(negSum));
    CHECK(negSum == Catch::Approx(-4.0f * v));
    CHECK(matrix.value(2, ParamId::TrackVolume).apply(0.5f) == 0.0f);
    CHECK(rig->mixer.applied(2).volume == 0);

    const auto lMix = mkLfo({mkTarget("track.volume", 80), mkTarget("track.volume", -80), mkTarget("track.volume", 40),
                             mkTarget("track.volume", -10)});
    stage.setParams(0, 2, LfoParams::fromModel(lMix));
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    v = stage.lfo(2).value();
    matrix.applyBlock(bank, sink);
    CHECK(matrix.value(2, ParamId::TrackVolume).offset01 == Catch::Approx(v * 0.30f));

    auto lPan = lMix;
    lPan.targets[0] = mkTarget("track.pan", 50);
    stage.setParams(0, 2, LfoParams::fromModel(lPan));
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    v = stage.lfo(2).value();
    matrix.applyBlock(bank, sink);
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Lfo) == Catch::Approx(-0.50f * v));
    CHECK(matrix.contribution(2, ParamId::TrackPan, ModSource::Lfo) == Catch::Approx(0.50f * v));
    CHECK(matrix.activeDestinations(2) == 2);
    CHECK(static_cast<int>(rig->mixer.applied(2).pan) ==
          std::clamp(static_cast<int>(std::lround(0.5f * v * 128.0f)), -64, 64));

    stage.setParams(0, 2, LfoParams{});
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    matrix.applyBlock(bank, sink);
    CHECK(matrix.activeDestinations(2) == 0);
}

TEST_CASE("b3d.lfo SendAmountB modulates the send B audio", "[engine][lfo][b3d]")
{
    auto rig = notetest::makeRig();
    auto buffers = std::make_unique<engine::BlockBuffers>();
    ScalingInsert sendBFx;
    engine::mix::Hooks hooks{};
    hooks.sendBFx = &sendBFx;
    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    FxSlotBank bank;
    banktest::build(bank);
    ModMatrix matrix;
    matrix.prepare();

    auto strip = mixertest::strip(100, 0, 0);
    strip.sendB = 0;
    rig->mixer.setStrip(0, 1, strip, 0);

    const auto run = [&](int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            buffers->activeTracks = 1u << 1;
            for (int f = 0; f < engine::kBlockFrames; ++f)
                buffers->track[1].l[f] = buffers->track[1].r[f] = 0.5f;
            matrix.applyBlock(bank, sink);
            rig->mixer.process(*buffers, hooks);
            if (! rig->mixer.sendBusBUsed())
                buffers->sendBusB.clear();
        }
    };

    run(6);
    CHECK_FALSE(rig->mixer.sendBusBUsed());
    CHECK(peakAbs(buffers->sendBusB.l, engine::kBlockFrames) == 0.0f);

    REQUIRE(matrix.set(1, ParamId::SendAmountB, ModSource::Lfo, engine::mod::ModKind::Offset, 0.8f));
    run(8);
    CHECK(rig->mixer.applied(1).sendB == 102);
    CHECK(rig->mixer.sendBusBUsed());
    CHECK(peakAbs(buffers->sendBusB.l, engine::kBlockFrames) > 0.05f);

    matrix.clear(1, ModSource::Lfo);
    run(12);
    CHECK(rig->mixer.applied(1).sendB == 0);
    CHECK(peakAbs(buffers->sendBusB.l, engine::kBlockFrames) == Catch::Approx(0.0f));

    strip.sendB = 100;
    rig->mixer.setStrip(0, 1, strip, 0);
    run(8);
    const float basePeak = peakAbs(buffers->sendBusB.l, engine::kBlockFrames);
    CHECK(basePeak > 0.05f);

    REQUIRE(matrix.set(1, ParamId::SendAmountB, ModSource::Lfo, engine::mod::ModKind::Offset, -0.5f));
    run(8);
    const float modDownPeak = peakAbs(buffers->sendBusB.l, engine::kBlockFrames);
    CHECK(rig->mixer.applied(1).sendB == 36);
    CHECK(modDownPeak > 0.0f);
    CHECK(modDownPeak < basePeak);
}

TEST_CASE("b3d.lfo Fx3P1..P6 reach FX slot 3", "[engine][lfo][b3d]")
{
    using engine::mod::FxKnobScope;
    const auto k1 = engine::mod::fxKnobOf(ParamId::Fx3P1);
    const auto k6 = engine::mod::fxKnobOf(ParamId::Fx3P6);
    CHECK(k1.unit == 2);
    CHECK(k1.k == 0);
    CHECK(k1.scope == FxKnobScope::Track);
    CHECK(k6.unit == 2);
    CHECK(k6.k == 5);
    CHECK(k6.scope == FxKnobScope::Track);

    FxSlotBank bank;
    banktest::build(bank);
    const int gainType = gainTestType(bank, fx::SlotKind::Insert);
    REQUIRE(gainType >= 0);
    const int slot = insertSlot(3, 2);
    bank.setType(slot, gainType);
    bank.setKnob(slot, gainType, 0, 0.5f);
    CHECK(bank.slot(slot).shell(gainType)->param(0) == Catch::Approx(0.5f));

    bank.setSlotModulation(slot, gainType, 0, -0.3f);
    CHECK(bank.slot(slot).shell(gainType)->param(0) == Catch::Approx(0.2f).margin(1e-6f));
    bank.setSlotModulation(slot, gainType, 0, 0.0f);
    CHECK(bank.slot(slot).shell(gainType)->param(0) == Catch::Approx(0.5f).margin(1e-6f));

    LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix matrix;
    matrix.prepare();
    RecordingSink sink;
    const auto l = mkLfo({mkTarget("fx3.p1", 80, 2)});
    stage.setParams(0, 3, LfoParams::fromModel(l));
    for (int i = 0; i < 4; ++i)
    {
        const auto ctx = makeCtx(i == 0);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
        matrix.applyBlock(bank, sink);
    }
    const float v = stage.lfo(3).value();
    REQUIRE(v > 0.0f);
    CHECK(sink.calls == 0);
    CHECK(bank.slot(slot).shell(gainType)->param(0) ==
          Catch::Approx(std::clamp(0.5f + v * 0.8f, 0.0f, 1.0f)).margin(1e-5f));

    auto cleared = LfoParams::fromModel(l);
    cleared.bypass = true;
    stage.setParams(0, 3, cleared);
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, {}, matrix);
    }
    matrix.applyBlock(bank, sink);
    CHECK(bank.slot(slot).shell(gainType)->param(0) == Catch::Approx(0.5f).margin(1e-6f));
}

TEST_CASE("b3d.lfo CLAP StripPlugMod active/release", "[engine][lfo][b3d]")
{
    LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix matrix;
    matrix.prepare();
    PlugRecorder rec;

    const auto l = mkLfo({mkTarget("clap.fx:2:1234", 100), mkTarget("clap.inst:5678", -50), mkTarget("clap.fx:9:1", 50),
                          mkTarget("clap.inst:", 50)});
    const auto p = LfoParams::fromModel(l);
    CHECK(p.targets[0].kind == engine::mod::LfoTargetKind::ClapFx);
    CHECK(p.targets[1].kind == engine::mod::LfoTargetKind::ClapTrack);
    CHECK_FALSE(p.targets[2].isActive());
    CHECK_FALSE(p.targets[3].isActive());

    stage.setParams(2, 1, p);
    {
        const auto ctx = makeCtx(true);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 2, {}, matrix, &PlugRecorder::pushTrack, &PlugRecorder::pushFx, &rec);
    }
    const float v = stage.lfo(1).value();
    REQUIRE(v > 0.0f);
    REQUIRE(rec.fxCount == 1);
    CHECK(rec.fxEv[0].slot == insertSlot(1, 2));
    CHECK(rec.fxEv[0].mod.scope == engine::mod::StripPlugScope::FxSlot);
    CHECK(rec.fxEv[0].mod.kind == engine::mod::StripPlugKind::Mod);
    CHECK(rec.fxEv[0].mod.flags == engine::mod::kStripModActive);
    CHECK(rec.fxEv[0].mod.clapId == 1234u);
    CHECK(rec.fxEv[0].mod.scene == 2u);
    CHECK(rec.fxEv[0].mod.track == 1u);
    CHECK(rec.fxEv[0].mod.value01 == Catch::Approx(std::clamp(0.5f + 0.5f * v, 0.0f, 1.0f)));
    REQUIRE(rec.trackCount == 1);
    CHECK(rec.trackEv[0].mod.scope == engine::mod::StripPlugScope::TrackInstrument);
    CHECK(rec.trackEv[0].mod.flags == engine::mod::kStripModActive);
    CHECK(rec.trackEv[0].mod.fxSlot == 0u);
    CHECK(rec.trackEv[0].mod.clapId == 5678u);
    CHECK(rec.trackEv[0].mod.value01 == Catch::Approx(std::clamp(0.5f - 0.25f * v, 0.0f, 1.0f)));

    rec.reset();
    auto moved = l;
    moved.targets[0] = mkTarget("clap.fx:0:1234", 100);
    stage.setParams(2, 1, LfoParams::fromModel(moved));
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 2, {}, matrix, &PlugRecorder::pushTrack, &PlugRecorder::pushFx, &rec);
    }
    REQUIRE(rec.fxCount == 2);
    CHECK(rec.fxEv[0].slot == insertSlot(1, 2));
    CHECK(rec.fxEv[0].mod.flags == engine::mod::kStripModRelease);
    CHECK(rec.fxEv[0].mod.value01 == 0.0f);
    CHECK(rec.fxEv[1].slot == insertSlot(1, 0));
    CHECK(rec.fxEv[1].mod.flags == engine::mod::kStripModActive);

    rec.reset();
    stage.setParams(2, 1, LfoParams{});
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 2, {}, matrix, &PlugRecorder::pushTrack, &PlugRecorder::pushFx, &rec);
    }
    REQUIRE(rec.fxCount == 1);
    CHECK(rec.fxEv[0].mod.flags == engine::mod::kStripModRelease);
    CHECK(rec.fxEv[0].mod.clapId == 1234u);
    REQUIRE(rec.trackCount == 1);
    CHECK(rec.trackEv[0].mod.flags == engine::mod::kStripModRelease);
    CHECK(rec.trackEv[0].mod.clapId == 5678u);

    rec.reset();
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 2, {}, matrix, &PlugRecorder::pushTrack, &PlugRecorder::pushFx, &rec);
    }
    CHECK(rec.fxCount == 0);
    CHECK(rec.trackCount == 0);
}

TEST_CASE("b3d.lfo LockSlot LfoDepth scaling and legacy compat", "[engine][lfo][b3d]")
{
    LfoStage stage;
    stage.prepare(44100.0);
    ModMatrix matrix;
    matrix.prepare();
    PlugRecorder rec;

    auto l = mkLfo({mkTarget("track.volume", 100), mkTarget("track.pan", -50), mkTarget("clap.inst:99", 80)});
    l.triggerMode = model::LfoTriggerMode::Retrigger;
    l.triggerOn = model::LfoTriggerOn::Step;
    stage.setParams(0, 0, LfoParams::fromModel(l));

    std::array<float, model::kLockSlotCount> values{};
    std::array<std::uint8_t, model::kLockSlotCount> change{};
    const auto depthSlot = static_cast<int>(model::LockSlot::LfoDepth);
    values[static_cast<std::size_t>(depthSlot)] = 63.0f;
    engine::notes::LockSet lock;
    lock.mask = 1ull << depthSlot;
    lock.values = values.data();
    lock.change = change.data();
    engine::notes::NoteEvent ev{};
    ev.track = 0;
    ev.kind = engine::notes::NoteKind::On;
    ev.source = engine::notes::NoteSource::Sequencer;
    ev.locks = &lock;
    const std::array<engine::notes::NoteEvent, 1> events{ev};

    {
        const auto ctx = makeCtx(true);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, events, matrix, &PlugRecorder::pushTrack, &PlugRecorder::pushFx, &rec);
    }
    const float v = stage.lfo(0).value();
    const float scale = model::lfo::depth01(63.0f);
    CHECK(stage.targetAmount(0, 0) == Catch::Approx(v * 1.0f * scale));
    CHECK(stage.targetAmount(0, 1) == Catch::Approx(v * -0.5f * scale));
    CHECK(stage.targetAmount(0, 2) == Catch::Approx(v * 0.8f * scale));

    values[static_cast<std::size_t>(depthSlot)] = 0.0f;
    rec.reset();
    {
        const auto ctx = makeCtx(false);
        base::rt::ScopedRealtimeThread rt;
        stage.process(ctx, 0, events, matrix, &PlugRecorder::pushTrack, &PlugRecorder::pushFx, &rec);
    }
    CHECK(stage.activeLfosMask() == 0u);
    CHECK(matrix.activeDestinations(0) == 0);
    CHECK(rec.fxCount == 0);
    REQUIRE(rec.trackCount == 1);
    CHECK(rec.trackEv[0].mod.flags == engine::mod::kStripModRelease);
    CHECK(rec.trackEv[0].mod.clapId == 99u);

    model::Lfo legacy;
    legacy.destination = "track.pan";
    legacy.depth = 63;
    const auto migrated = LfoParams::fromModel(legacy);
    CHECK(migrated.destination == ParamId::TrackPan);
    CHECK(migrated.targets[0].dest == ParamId::TrackPan);
    CHECK(migrated.targets[0].depth == 63);

    LfoStage direct;
    direct.prepare(44100.0);
    ModMatrix directMatrix;
    directMatrix.prepare();
    LfoParams lp;
    lp.shape = model::LfoShape::SawDown;
    lp.destination = ParamId::TrackVolume;
    lp.depth = 63;
    direct.setParams(0, 4, lp);
    {
        const auto ctx = makeCtx(true);
        base::rt::ScopedRealtimeThread rt;
        direct.process(ctx, 0, {}, directMatrix);
    }
    const float dv = direct.lfo(4).value();
    CHECK(direct.appliedDestination(4) == ParamId::TrackVolume);
    CHECK(direct.targetAmount(4, 0) == Catch::Approx(dv * model::lfo::depth01(63.0f)));
    CHECK(direct.amount(4) == Catch::Approx(direct.targetAmount(4, 0)));
}

TEST_CASE("b3d.xyfx target rack routing and BOMB #1", "[engine][xyfx][b3d]")
{
    engine::fxbank::XyFx xy;
    CHECK(xy.targetRack() == -1);
    xy.setTargetRack(-5);
    CHECK(xy.targetRack() == -1);
    xy.setTargetRack(0);
    CHECK(xy.targetRack() == 0);
    xy.setTargetRack(15);
    CHECK(xy.targetRack() == 15);
    xy.setTargetRack(99);
    CHECK(xy.targetRack() == 15);
    xy.onField(engine::fxbank::XyField::TargetRack, 4.0f);
    CHECK(xy.targetRack() == 4);
    xy.onField(engine::fxbank::XyField::TargetRack, -10.0f);
    CHECK(xy.targetRack() == -1);

    mixertest::Rig rig;
    rig.m().prepare(44100.0, engine::kBlockFrames);
    rig.m().setTrackRackBus(0, 0, 0);
    rig.m().setTrackRackBus(0, 1, 3);
    rig.m().setTrackRackBus(0, 2, 15);
    ScalingInsert xyScale;
    rig.hooks.xyFx = &xyScale;
    rig.hooks.xyFxAwake = true;

    // Settle ramps with unity XY FX (no rackFx hooks, proving hasRackXy alone wakes processRacks).
    rig.hooks.xyFxTargetRack = -1;
    for (int i = 0; i < 12; ++i)
        rig.dc(0b111u, 0.4f);
    const float baseMaster = rig.m().meters().peak[engine::mix::kMeterMaster][0];
    const std::array<float, 3> baseRack{rig.m().meters().rackPeak[0][0], rig.m().meters().rackPeak[3][0],
                                        rig.m().meters().rackPeak[15][0]};
    REQUIRE(baseMaster > 0.5f);
    REQUIRE(baseRack[0] > 0.1f);
    REQUIRE(baseRack[1] > 0.1f);
    REQUIRE(baseRack[2] > 0.1f);

    // targetRack == -1 processes Master only.
    xyScale.gain = 0.25f;
    xyScale.calls = 0;
    rig.hooks.xyFxTargetRack = -1;
    rig.dc(0b111u, 0.4f);
    CHECK(xyScale.calls == 1);
    CHECK(rig.m().meters().rackPeak[0][0] == Catch::Approx(baseRack[0]));
    CHECK(rig.m().meters().rackPeak[3][0] == Catch::Approx(baseRack[1]));
    CHECK(rig.m().meters().rackPeak[15][0] == Catch::Approx(baseRack[2]));
    CHECK(rig.m().meters().peak[engine::mix::kMeterMaster][0] == Catch::Approx(baseMaster * 0.25f));

    // targetRack == 3 processes only Rack 3.
    xyScale.gain = 1.0f;
    rig.dc(0b111u, 0.4f);
    xyScale.gain = 0.25f;
    xyScale.calls = 0;
    rig.hooks.xyFxTargetRack = 3;
    rig.dc(0b111u, 0.4f);
    CHECK(xyScale.calls == 1);
    CHECK_FALSE(rig.m().rackIdleForXy(3));
    CHECK(rig.m().meters().rackPeak[3][0] == Catch::Approx(baseRack[1] * 0.25f));
    CHECK(rig.m().meters().rackPeak[0][0] == Catch::Approx(baseRack[0]));
    CHECK(rig.m().meters().rackPeak[15][0] == Catch::Approx(baseRack[2]));
    CHECK(rig.m().meters().peak[engine::mix::kMeterMaster][0] > baseMaster * 0.5f);

    // Boundary targetRacks 0 and 15 process only themselves.
    xyScale.gain = 1.0f;
    rig.dc(0b111u, 0.4f);
    xyScale.gain = 0.25f;
    xyScale.calls = 0;
    rig.hooks.xyFxTargetRack = 0;
    rig.dc(0b111u, 0.4f);
    CHECK(xyScale.calls == 1);
    CHECK(rig.m().meters().rackPeak[0][0] == Catch::Approx(baseRack[0] * 0.25f));
    CHECK(rig.m().meters().rackPeak[3][0] == Catch::Approx(baseRack[1]));
    CHECK(rig.m().meters().rackPeak[15][0] == Catch::Approx(baseRack[2]));

    xyScale.gain = 1.0f;
    rig.dc(0b111u, 0.4f);
    xyScale.gain = 0.25f;
    xyScale.calls = 0;
    rig.hooks.xyFxTargetRack = 15;
    rig.dc(0b111u, 0.4f);
    CHECK(xyScale.calls == 1);
    CHECK(rig.m().meters().rackPeak[15][0] == Catch::Approx(baseRack[2] * 0.25f));
    CHECK(rig.m().meters().rackPeak[0][0] == Catch::Approx(baseRack[0]));
    CHECK(rig.m().meters().rackPeak[3][0] == Catch::Approx(baseRack[1]));

    // BOMB #1: muted and settled-closed target rack is skipped and marked idle for XY.
    engine::mix::RackBusParams muted;
    muted.volume = 100;
    muted.mute = true;
    rig.m().setRackBus(0, 3, muted, 0);
    for (int i = 0; i < 12; ++i)
        rig.dc(0b111u, 0.4f);
    xyScale.calls = 0;
    rig.hooks.xyFxTargetRack = 3;
    rig.dc(0b111u, 0.4f);
    CHECK(xyScale.calls == 0);
    CHECK(rig.m().rackIdleForXy(3));
}

TEST_CASE("b3d.twolayer.ribbon bus-level targets are not duplicated per track", "[engine][ribbon][b3d]")
{
    auto rig = notetest::makeRig();
    rig->sources.setFocusedRack(2);
    rig->mixer.setGlobal(engine::mix::GlobalParam::SendReturnVolume, 40.0f);
    rig->mixer.setGlobal(engine::mix::GlobalParam::SendBReturnVolume, 45.0f);
    engine::mix::RackBusParams rack;
    rack.volume = 50;
    rack.pan = -20;
    rack.send = 10;
    rack.sendB = 15;
    rig->mixer.setRackBus(2, 2, rack);
    rig->mixer.setRackBus(5, 5, rack);

    FxSlotBank bank;
    banktest::build(bank);
    bank.setFocusedRack(2);
    const int insertType = gainTestType(bank, fx::SlotKind::Insert);
    const int sendType = gainTestType(bank, fx::SlotKind::Send);
    REQUIRE(insertType >= 0);
    REQUIRE(sendType >= 0);
    for (int u = 0; u < 3; ++u)
    {
        bank.setType(rackSlot(2, u), insertType);
        bank.setKnob(rackSlot(2, u), insertType, 0, 0.25f);
        bank.setType(rackSlot(5, u), insertType);
        bank.setKnob(rackSlot(5, u), insertType, 0, 0.25f);
    }
    for (int u = 0; u < 2; ++u)
    {
        bank.setType(sendASlot(u), sendType);
        bank.setKnob(sendASlot(u), sendType, 0, 0.2f);
        bank.setType(sendBSlot(u), sendType);
        bank.setKnob(sendBSlot(u), sendType, 0, 0.2f);
    }

    engine::mod::Ribbon ribbon;
    ribbon.prepare(44100.0);
    ribbon.setFocusedRack(2);
    ribbon.setMode(engine::mod::Ribbon::Mode::User1);
    ribbon.setApplyTo(engine::mod::Ribbon::ApplyTo::HeldPads);
    const std::array<ParamId, 8> user1{ParamId::RackVolume, ParamId::RackPan,          ParamId::RackSendA,
                                       ParamId::RackSendB,  ParamId::RackFx1P1,        ParamId::RackFx2P3,
                                       ParamId::RackFx3P6,  ParamId::ProjectSendVolume};
    for (int i = 0; i < 8; ++i)
        ribbon.setItem(0, i, ribbonItem(user1[static_cast<std::size_t>(i)]));

    ModMatrix matrix;
    matrix.prepare();
    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);

    ribbon.observe({}, {});
    REQUIRE(ribbon.targetTracks() == 0);
    ribbon.onStrip(127, true);
    ribbon.publish(matrix);
    CHECK(matrix.activeDestinations(0) == 8);
    CHECK(matrix.value(0, ParamId::RackVolume).hasOverride);
    CHECK(matrix.value(0, ParamId::RackVolume).override01 == Catch::Approx(1.0f));
    for (int t = 1; t < engine::kTracks; ++t)
        CHECK(matrix.activeDestinations(t) == 0);

    matrix.applyBlock(bank, sink);
    CHECK(rig->mixer.appliedRackBus(2).volume == 127);
    CHECK(rig->mixer.appliedRackBus(2).pan == 64);
    CHECK(rig->mixer.appliedRackBus(2).send == 127);
    CHECK(rig->mixer.appliedRackBus(2).sendB == 127);
    CHECK(rig->mixer.appliedSendReturn(0) == 127);
    CHECK(bank.slot(rackSlot(2, 0)).shell(insertType)->param(0) == Catch::Approx(1.0f));
    CHECK(rig->mixer.appliedRackBus(5).volume == 50);

    // Focus switch cleanly releases rack 2 and moves modulation to rack 5.
    rig->sources.setFocusedRack(5);
    bank.setFocusedRack(5);
    ribbon.setFocusedRack(5);
    matrix.touch(0);
    matrix.applyBlock(bank, sink);
    CHECK(rig->mixer.appliedRackBus(2).volume == 50);
    CHECK(rig->mixer.appliedRackBus(5).volume == 127);
    CHECK(bank.slot(rackSlot(5, 0)).shell(insertType)->param(0) == Catch::Approx(1.0f));
    bank.setFocusedRack(2);
    CHECK(bank.slot(rackSlot(2, 0)).shell(insertType)->param(0) == Catch::Approx(0.25f));
    bank.setFocusedRack(5);

    // User2 bus targets (Send B volume, Send A/B FX1..2) apply with zero held pads.
    ribbon.setMode(engine::mod::Ribbon::Mode::User2);
    const std::array<ParamId, 5> user2{ParamId::ProjectSendBVolume, ParamId::SendAFx1P1, ParamId::SendAFx2P6,
                                       ParamId::SendBFx1P1, ParamId::SendBFx2P6};
    for (int i = 0; i < 5; ++i)
        ribbon.setItem(1, i, ribbonItem(user2[static_cast<std::size_t>(i)]));
    ribbon.onStrip(127, true);
    ribbon.publish(matrix);
    CHECK(matrix.activeDestinations(0) == 5);
    for (int t = 1; t < engine::kTracks; ++t)
        CHECK(matrix.activeDestinations(t) == 0);
    matrix.applyBlock(bank, sink);
    CHECK(rig->mixer.appliedSendReturn(1) == 127);
    CHECK(bank.slot(sendASlot(0)).shell(sendType)->param(0) == Catch::Approx(1.0f));
    CHECK(bank.slot(sendBSlot(0)).shell(sendType)->param(0) == Catch::Approx(1.0f));

    ribbon.onStrip(127, false);
    ribbon.publish(matrix);
    matrix.applyBlock(bank, sink);
    CHECK(matrix.activeDestinations(0) == 0);
    CHECK(rig->mixer.appliedSendReturn(1) == 45);
    CHECK(bank.slot(sendASlot(0)).shell(sendType)->param(0) == Catch::Approx(0.2f));
    CHECK(bank.slot(sendBSlot(0)).shell(sendType)->param(0) == Catch::Approx(0.2f));

    // AllTracks with mixed TrackVolume + 7 bus targets: only TrackVolume fans out 16x.
    ribbon.setMode(engine::mod::Ribbon::Mode::User1);
    ribbon.setItem(0, 0, ribbonItem(ParamId::TrackVolume));
    ribbon.setApplyTo(engine::mod::Ribbon::ApplyTo::AllTracks);
    ribbon.onStrip(127, true);
    ribbon.observe({}, {});
    ribbon.publish(matrix);
    CHECK(matrix.activeDestinations(0) == 8);
    for (int t = 0; t < engine::kTracks; ++t)
    {
        CHECK(matrix.modulated(t, ParamId::TrackVolume));
        if (t > 0)
            CHECK(matrix.activeDestinations(t) == 1);
    }
}

TEST_CASE("b3d.twolayer.motion bus-level lanes are not duplicated per track", "[engine][motion][b3d]")
{
    auto scene = std::make_unique<model::Scene>();
    scene->patterns[0].length = 16;
    const std::array<const char*, 13> keys{"rack.volume",         "rack.pan",     "rack.send",    "rack.sendB",
                                           "rack.fx1.p1",         "rack.fx2.p1",  "rack.fx3.p1",  "project.sendVolume",
                                           "project.sendBVolume", "sendA.fx1.p1", "sendA.fx2.p1", "sendB.fx1.p1",
                                           "sendB.fx2.p1"};
    for (const char* key : keys)
        scene->tracks[0].motion.push_back(motionLane(key, 0));

    MotionPtr set{engine::mod::buildMotion(*scene, 0)};
    REQUIRE(set != nullptr);
    REQUIRE(set->lanes.size() == 13);

    engine::mod::MotionPlayer player;
    player.install(0, 0, set.get());
    ModMatrix matrix;
    matrix.prepare();
    engine::BlockContext ctx{};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    ctx.bpm = 120.0;
    ctx.playing = true;
    ctx.ppqStart = 1.0;
    ctx.ppqEnd = 1.25;
    engine::BlockBuffers::Timing timing{};
    timing.scene = 0;
    timing.pattern = 0;
    timing.patternStartPpq = 0.0;

    player.process(ctx, timing, matrix);
    CHECK(player.published() == 13);
    CHECK(matrix.activeDestinations(0) == 13);
    for (int t = 1; t < engine::kTracks; ++t)
        CHECK(matrix.activeDestinations(t) == 0);

    auto rig = notetest::makeRig();
    rig->sources.setFocusedRack(0);
    rig->mixer.setGlobal(engine::mix::GlobalParam::SendReturnVolume, 10.0f);
    rig->mixer.setGlobal(engine::mix::GlobalParam::SendBReturnVolume, 12.0f);
    engine::mix::RackBusParams rack;
    rack.volume = 10;
    rack.pan = 12;
    rack.send = 0;
    rack.sendB = 0;
    rig->mixer.setRackBus(0, 0, rack);

    FxSlotBank bank;
    banktest::build(bank);
    bank.setFocusedRack(0);
    const int insertType = gainTestType(bank, fx::SlotKind::Insert);
    const int sendType = gainTestType(bank, fx::SlotKind::Send);
    REQUIRE(insertType >= 0);
    REQUIRE(sendType >= 0);
    for (int u = 0; u < 3; ++u)
    {
        bank.setType(rackSlot(0, u), insertType);
        bank.setKnob(rackSlot(0, u), insertType, 0, 0.1f);
    }
    for (int u = 0; u < 2; ++u)
    {
        bank.setType(sendASlot(u), sendType);
        bank.setKnob(sendASlot(u), sendType, 0, 0.1f);
        bank.setType(sendBSlot(u), sendType);
        bank.setKnob(sendBSlot(u), sendType, 0, 0.1f);
    }

    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    matrix.applyBlock(bank, sink);
    CHECK(rig->mixer.appliedRackBus(0).volume == 64);
    CHECK(rig->mixer.appliedRackBus(0).pan == 0);
    CHECK(rig->mixer.appliedRackBus(0).send == 64);
    CHECK(rig->mixer.appliedRackBus(0).sendB == 64);
    CHECK(rig->mixer.appliedSendReturn(0) == 64);
    CHECK(rig->mixer.appliedSendReturn(1) == 64);
    for (int u = 0; u < 3; ++u)
        CHECK(bank.slot(rackSlot(0, u)).shell(insertType)->param(0) == Catch::Approx(0.5f).margin(1e-5f));
    for (int u = 0; u < 2; ++u)
    {
        CHECK(bank.slot(sendASlot(u)).shell(sendType)->param(0) == Catch::Approx(0.5f).margin(1e-5f));
        CHECK(bank.slot(sendBSlot(u)).shell(sendType)->param(0) == Catch::Approx(0.5f).margin(1e-5f));
    }

    ctx.playing = false;
    player.process(ctx, timing, matrix);
    CHECK(player.published() == 0);
    CHECK(matrix.activeDestinations(0) == 0);
    matrix.applyBlock(bank, sink);
    CHECK(rig->mixer.appliedRackBus(0).volume == 10);
    CHECK(rig->mixer.appliedRackBus(0).pan == 12);
    CHECK(rig->mixer.appliedSendReturn(0) == 10);
    CHECK(rig->mixer.appliedSendReturn(1) == 12);
    CHECK(bank.slot(rackSlot(0, 0)).shell(insertType)->param(0) == Catch::Approx(0.1f).margin(1e-5f));
    CHECK(bank.slot(sendBSlot(1)).shell(sendType)->param(0) == Catch::Approx(0.1f).margin(1e-5f));
}
