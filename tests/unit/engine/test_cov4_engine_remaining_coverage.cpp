// PR-COV-4 Pass 2 QA: targeted branch coverage for engine remaining gaps across
// Ribbon.h, EngineBridge.cpp, GlobalVoicePoolCold.cpp, GlobalVoicePoolSteal.cpp,
// SourceBank.cpp, Sequencer.cpp, and AnalogFilterSlot.cpp.
#include "base/rt/CaptureHub.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/mod/Ribbon.h"
#include "engine/notes/NoteRouter.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/Sequencer.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/SliceMap.h"
#include "engine/voice/stretch/StretcherBank.h"
#include "fx/effects/Plugin.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

namespace
{
using engine::BlockBuffers;
using engine::BlockContext;
using engine::Engine;
using engine::afs::AnalogFilterSlot;
using engine::afs::ExternalLoop;
using engine::afs::Route;
using engine::bridge::ControlId;
using engine::bridge::EngineBridge;
using engine::bridge::InstallKind;
using engine::bridge::RibbonTargetMsg;
using engine::mod::ModKind;
using engine::mod::ModSource;
using engine::mod::Ribbon;
using engine::mod::RibbonItem;
using engine::mod::RibbonMode;
using engine::mod::RibbonPlugKind;
using engine::mod::StripPlugMod;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteRouter;
using engine::notes::NoteSink;
using engine::notes::NoteSource;
using engine::notes::PadState;
using engine::notes::TrackType;
using engine::seq::PatternData;
using engine::seq::Sequencer;
using engine::sources::InstrumentSource;
using engine::sources::SourceBank;
using engine::voice::GlobalVoicePool;
using engine::voice::PlaybackParams;
using engine::voice::SampleBuffer;
using engine::voice::SliceMap;
using engine::voice::StretchMode;
using engine::voice::stretch::StretcherBank;

struct FakeMatrix
{
    int capacity = 1000;
    int refuses = 0;
    std::map<std::tuple<int, int, int>, std::pair<ModKind, float>> live;

    bool set(int track, params::ParamId dest, ModSource src, ModKind kind, float value) noexcept
    {
        const auto key = std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src));
        if (live.count(key) == 0 && static_cast<int>(live.size()) >= capacity)
        {
            ++refuses;
            return false;
        }
        live[key] = {kind, value};
        return true;
    }

    void clear(int track, params::ParamId dest, ModSource src) noexcept
    {
        live.erase(std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src)));
    }
};

struct BoundedSink
{
    int maxPush = 1000;
    int pushes = 0;
    std::vector<NoteEvent> events;

    bool push(const NoteEvent& e) noexcept
    {
        if (pushes >= maxPush)
            return false;
        ++pushes;
        events.push_back(e);
        return true;
    }
};

struct PendingQueue
{
    std::vector<NoteEvent> events;
    template <class Pred> void takePending(Pred&& pred) noexcept
    {
        std::vector<NoteEvent> kept;
        for (const auto& e : events)
            if (! pred(e))
                kept.push_back(e);
        events = std::move(kept);
    }
};

struct FakeInstrument final : InstrumentSource
{
    bool isSounding = true;
    bool emitAudio = true;
    int notesOff = 0;
    int drops = 0;
    std::vector<NoteEvent> pushed;

    void push(const NoteEvent& e) noexcept override { pushed.push_back(e); }
    void allNotesOff(int) noexcept override { ++notesOff; }
    bool render(const BlockContext&, float* l, float* r) noexcept override
    {
        if (! emitAudio)
            return false;
        std::fill_n(l, engine::kBlockFrames, 0.25f);
        std::fill_n(r, engine::kBlockFrames, -0.25f);
        return true;
    }
    bool sounding() const noexcept override { return isSounding; }
    void drop(const BlockContext&) noexcept override { ++drops; }
};

struct FakeNoteSink final : NoteSink
{
    int pushed = 0;
    int notesOff = 0;
    void push(const NoteEvent&) noexcept override { ++pushed; }
    void allNotesOff(int) noexcept override { ++notesOff; }
};

struct FakeEventSink final : engine::EventSink
{
    std::vector<engine::EngineEvent> events;
    bool pushEvent(const engine::EngineEvent& e) noexcept override
    {
        events.push_back(e);
        return true;
    }
};

struct FakeInsertHook final : engine::mix::BusInsert
{
    int calls = 0;
    void process(float* l, float* r) noexcept override
    {
        ++calls;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            l[i] *= 0.5f;
            r[i] *= 0.5f;
        }
    }
};

struct OwnedSample
{
    SampleBuffer* buf = nullptr;

    explicit OwnedSample(int frames, float value = 0.5f)
    {
        buf = dsp::allocateSampleBuffer(frames, 2, 44100.0);
        REQUIRE(buf != nullptr);
        buf->refs.store(1, std::memory_order_relaxed);
        std::fill_n(dsp::writableChannel(buf, 0), frames, value);
        std::fill_n(dsp::writableChannel(buf, 1), frames, value);
    }
    ~OwnedSample()
    {
        if (buf != nullptr)
        {
            buf->refs.store(0, std::memory_order_relaxed);
            dsp::freeSampleBuffer(buf);
        }
    }
    OwnedSample(const OwnedSample&) = delete;
    OwnedSample& operator=(const OwnedSample&) = delete;
};

BlockContext makeBlock(double ppq0, double ppq1, bool playing, double bpm = 120.0, int frames = engine::kBlockFrames)
{
    BlockContext ctx{};
    ctx.sampleRate = 44100.0;
    ctx.frames = frames;
    ctx.bpm = bpm;
    ctx.playing = playing;
    ctx.ppqStart = ppq0;
    ctx.ppqEnd = ppq1;
    return ctx;
}

engine::BlockBuffers::Timing makeTiming(int scene, int pattern, double startPpq, bool preCount = false)
{
    engine::BlockBuffers::Timing t{};
    t.scene = scene;
    t.pattern = pattern;
    t.patternStartPpq = startPpq;
    t.preCount = preCount;
    return t;
}

void runEngineBlocks(Engine& e, int count)
{
    alignas(16) std::array<float, engine::kBlockFrames> outL{};
    alignas(16) std::array<float, engine::kBlockFrames> outR{};
    std::array<float*, engine::Engine::kOutputs> out{};
    out[0] = outL.data();
    out[1] = outR.data();
    engine::AudioIO io{};
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    for (int i = 0; i < count; ++i)
        e.process(io);
}
} // namespace

TEST_CASE("cov4 ribbon: quantize filter, pitch bend retry, expression CC/bend drops and strip mods",
          "[engine][ribbon][cov4]")
{
    Ribbon r;
    r.prepare(44100.0);
    r.setApplyTo(engine::mod::RibbonApplyTo::SelectedTrack);
    r.setFocusedRack(0);
    r.setMode(RibbonMode::Repeat);
    r.onStrip(64, true);

    PendingQueue pq;
    NoteEvent nonPad{};
    nonPad.source = NoteSource::Sequencer;
    nonPad.kind = NoteKind::On;
    nonPad.track = 0;
    nonPad.rack = 0;
    NoteEvent offPad{};
    offPad.source = NoteSource::Pad;
    offPad.kind = NoteKind::Off;
    offPad.track = 0;
    NoteEvent otherRack{};
    otherRack.source = NoteSource::Pad;
    otherRack.kind = NoteKind::On;
    otherRack.track = 0;
    otherRack.rack = 2;
    NoteEvent goodPad = otherRack;
    goodPad.rack = 0;
    pq.events = {nonPad, offPad, otherRack, goodPad};
    r.quantizePadHits(makeBlock(0.0, 0.1, true), pq);
    CHECK(pq.events.size() == 3);

    // Repeat collect drop path when sink refuses.
    BoundedSink fullSink;
    fullSink.maxPush = 0;
    r.collect(makeBlock(0.0, 0.1, true), fullSink);
    CHECK(r.droppedHits() >= 1);

    // Pitch bend refusal and retry via FakeMatrix.
    r.setMode(RibbonMode::Pitch);
    r.onPitchBend(0, 16383);
    FakeMatrix fm;
    fm.capacity = 0;
    r.publish(fm);
    CHECK(r.matrixRefusals() >= 1);
    fm.capacity = 100;
    r.publish(fm);
    CHECK(fm.live.count(std::make_tuple(0, static_cast<int>(params::ParamId::PlaybackPitch),
                                        static_cast<int>(ModSource::PitchBend))) == 1u);

    // collectExpression: non-finite pitch range, full sink on bend, rack switch release drop, MidiCc edge cases.
    r.setPitchRange(-200, 200);
    r.onStrip(127, true);
    PadState pads{};
    pads.selected = 1;
    r.observe({}, pads);
    BoundedSink exprSink;
    exprSink.maxPush = 1;
    r.collectExpression(makeBlock(0.0, 0.1, true), exprSink, 0x0003u);
    CHECK(exprSink.events.size() == 1);

    // Switch rack while bend active with full sink (increments dropped_ on release).
    r.setFocusedRack(1);
    exprSink.maxPush = 0;
    const auto dropsBefore = r.droppedHits();
    r.collectExpression(makeBlock(0.0, 0.1, true), exprSink, 0x0003u);
    CHECK(r.droppedHits() > dropsBefore);

    // Restore sink so release succeeds, then test MidiCc with invalid ccNo (>119), NaN range, explicit channel, and
    // full sink.
    exprSink.maxPush = 100;
    r.collectExpression(makeBlock(0.0, 0.1, true), exprSink, 0x0003u);
    r.setMode(RibbonMode::User1);
    RibbonItem ccBad{};
    ccBad.plugKind = RibbonPlugKind::MidiCc;
    ccBad.ccNo = 120;
    r.setItem(0, 0, ccBad);
    RibbonItem ccNan{};
    ccNan.plugKind = RibbonPlugKind::MidiCc;
    ccNan.ccNo = 74;
    ccNan.channel = 5;
    ccNan.bottom01 = std::numeric_limits<float>::quiet_NaN();
    ccNan.top01 = 1.0f;
    r.setItem(0, 1, ccNan);
    exprSink.maxPush = exprSink.pushes;
    r.collectExpression(makeBlock(0.0, 0.1, true), exprSink, 0x0002u);
    CHECK(r.droppedHits() > dropsBefore);
    exprSink.maxPush = 1000;
    r.collectExpression(makeBlock(0.0, 0.1, true), exprSink, 0x0002u);

    // collectStripMods: ClapTrack + ClapFx active (mod + stepped flags), NaN range, cross-rack FX defer, release.
    RibbonItem trackMod{};
    trackMod.plugKind = RibbonPlugKind::ClapTrack;
    trackMod.clapId = 42;
    trackMod.flags = 3; // mod + stepped
    trackMod.bottom01 = std::numeric_limits<float>::quiet_NaN();
    trackMod.top01 = 0.8f;
    r.setItem(0, 2, trackMod);

    RibbonItem fxMod{};
    fxMod.plugKind = RibbonPlugKind::ClapFx;
    fxMod.clapId = 99;
    fxMod.scope = 0;
    fxMod.flags = 3;
    fxMod.bottom01 = std::numeric_limits<float>::quiet_NaN();
    fxMod.top01 = 0.5f;
    r.setItem(0, 3, fxMod);

    RibbonItem fxOutOfRange = fxMod;
    fxOutOfRange.scope = static_cast<std::uint16_t>(base::kTotalFxChainSlots + 1);
    r.setItem(0, 4, fxOutOfRange);

    std::vector<StripPlugMod> trkMods;
    std::vector<StripPlugMod> fxMods;
    r.collectStripMods([&](int, int, const StripPlugMod& m) { trkMods.push_back(m); },
                       [&](int, const StripPlugMod& m) { fxMods.push_back(m); }, 0x0002u);
    REQUIRE_FALSE(trkMods.empty());
    REQUIRE_FALSE(fxMods.empty());
    CHECK(trkMods.back().kind == engine::mod::StripPlugKind::Mod);
    CHECK((trkMods.back().flags & engine::mod::kStripModStepped) != 0);
    CHECK(fxMods.back().kind == engine::mod::StripPlugKind::Mod);

    // Switch rack to trigger cross-rack FX defer and ClapTrack release.
    r.setFocusedRack(2);
    trkMods.clear();
    fxMods.clear();
    r.collectStripMods([&](int, int, const StripPlugMod& m) { trkMods.push_back(m); },
                       [&](int, const StripPlugMod& m) { fxMods.push_back(m); }, 0x0002u);
    REQUIRE_FALSE(trkMods.empty());
    REQUIRE_FALSE(fxMods.empty());
    CHECK((fxMods.front().flags & engine::mod::kStripModRelease) != 0);

    // Release strip cleanly.
    r.onStrip(64, false);
    r.collectStripMods([&](int, int, const StripPlugMod& m) { trkMods.push_back(m); },
                       [&](int, const StripPlugMod& m) { fxMods.push_back(m); }, 0x0002u);
}

TEST_CASE("cov4 engine bridge: validation guards, control routing, ribbon target and lifecycle",
          "[engine][bridge][cov4]")
{
    auto engine = std::make_unique<Engine>();
    engine->prepare(engine::EngineConfig{});
    {
        EngineBridge bridge(*engine);
        CHECK_FALSE(bridge.setFxSidechain(0, -1, model::SidechainSource{}));
        CHECK_FALSE(bridge.setFxSidechain(0, engine::fxbank::kFxSlots, model::SidechainSource{}));
        CHECK_FALSE(bridge.prefetchFxPhysical(-1, 0));
        CHECK_FALSE(bridge.prefetchFxPhysical(0, -1));
        CHECK_FALSE(bridge.prefetchFxPhysical(0, 64));
        CHECK_FALSE(bridge.prefetchFx(-1, 0));
        CHECK_FALSE(bridge.prefetchFx(engine::fxbank::kFxSlots, 0));
        CHECK_FALSE(bridge.prefetchFx(0, 64));
        CHECK(bridge.cancelPatternForScope(model::PatternScope::Global, 0, 0));
        CHECK(bridge.setTrackRackBus(0, 0, -5));
        CHECK(bridge.setTrackRackBus(0, 0, 99));
        CHECK(bridge.queuedPatternFor(0, 0) >= -1);

        // Install invalid scene/index items and CaptureHub.
        CHECK(bridge.install(InstallKind::Pattern, 0, 99, std::make_unique<PatternData>()));
        CHECK(bridge.install(InstallKind::Motion, 99, 0, std::make_unique<engine::mod::MotionSet>()));
        CHECK(bridge.installSample(0, 99, nullptr));
        CHECK(bridge.install(InstallKind::SliceMap, 0, 99, std::make_unique<SliceMap>()));
        CHECK(bridge.install(InstallKind::Instrument, 0, 99, std::unique_ptr<InstrumentSource>(new FakeInstrument())));
        CHECK(bridge.installRaw(InstallKind::FxPlugin, 0, 999, nullptr, nullptr));
        auto* hub = new base::capture::CaptureHub();
        REQUIRE(hub->ring.allocate(1024));
        CHECK(bridge.installRaw(InstallKind::CaptureHub, 0, 0, hub, base::capture::releaseCaptureHub));

        // RibbonTargetMsg with out-of-range kind and paramId.
        RibbonTargetMsg rtm{};
        rtm.set = 0;
        rtm.place = 0;
        rtm.kind = 99;
        rtm.paramId = -1;
        CHECK(bridge.post(rtm));

        // Control messages previously uncovered in applyControl().
        const std::pair<ControlId, float> controls[] = {
            {ControlId::Erase, 0.0f},
            {ControlId::RecordArm, 1.0f},
            {ControlId::LfoSyncTable, 0.0f},
            {ControlId::MasterLimiter, 1.0f},
            {ControlId::Monitor, 1.0f},
            {ControlId::MainKnob, 0.5f},
            {ControlId::AfsDrive, 512.0f},
            {ControlId::FxQuirkProfile, 0.0f},
            {ControlId::RibbonMode, -5.0f},
            {ControlId::RibbonMode, 99.0f},
            {ControlId::SamplingThreshold, 10.0f},
            {ControlId::SamplingLength, 1.0f},
            {ControlId::SamplingQuantize, 1.0f},
            {ControlId::SamplingScreen, 1.0f},
            {ControlId::SamplingRec, 0.0f},
            {ControlId::SamplingDrop, 0.0f},
            {ControlId::MidiSyncSource, -1.0f},
            {ControlId::MidiSyncSource, 99.0f},
            {ControlId::MidiBankProgram, 0.0f},
            {ControlId::LiveLength, 0.0f},
            {ControlId::LiveLoopAfterRec, 1.0f},
            {ControlId::LiveOverdub, 0.0f},
            {ControlId::LiveNudge, 0.0f},
            {ControlId::LiveTakeReady, 0.0f},
            {ControlId::LiveUnload, 0.0f},
            {ControlId::Count, 0.0f},
        };
        for (const auto& [id, val] : controls)
            CHECK(bridge.control(id, val, true, 0, 0));

        // Switch commands: CancelScope and Cancel.
        engine::bridge::SwitchMsg sw{};
        sw.op = engine::bridge::SwitchOp::CancelScope;
        CHECK(bridge.post(sw));
        sw.op = engine::bridge::SwitchOp::Cancel;
        CHECK(bridge.post(sw));
        sw.op = engine::bridge::SwitchOp::Switchable;
        CHECK(bridge.post(sw));
        sw.op = engine::bridge::SwitchOp::Unit;
        CHECK(bridge.post(sw));

        runEngineBlocks(*engine, 4);
        bridge.collect();
        CHECK(bridge.applied() > 0);
        // Leave one queued message behind to cover destructor cleanup of msgs_.
        CHECK(bridge.control(ControlId::RecordArm, 0.0f));
    }
    // EngineBridge destructor must release all queues/objects cleanly.
    CHECK(engine != nullptr);
}

TEST_CASE("cov4 global voice pool: cold guards, stealing tiers, steal tails and noteOff", "[engine][voicepool][cov4]")
{
    GlobalVoicePool pool;
    pool.prepare(std::numeric_limits<double>::quiet_NaN(), 0);
    CHECK(pool.sampleRate() == 0.0);
    CHECK_FALSE(pool.setSampleRate(-48000.0));
    REQUIRE(pool.setSampleRate(44100.0));
    pool.setTempo(std::numeric_limits<double>::quiet_NaN());
    pool.setTempo(-1.0);
    pool.setSoftVoiceCap(0);
    CHECK(pool.softVoiceCap() == 1);
    pool.setSoftVoiceCap(9999);
    CHECK(pool.softVoiceCap() == base::kGlobalVoices);

    // Invalid rack/track/slot/source/field guards.
    CHECK(pool.voicesForRack(-1) == 0);
    CHECK(pool.slotVoice(-1) == nullptr);
    CHECK(static_cast<const GlobalVoicePool&>(pool).slotVoice(999) == nullptr);
    CHECK_FALSE(pool.slotMeta(-1).occupied);
    pool.setSlotSlice(-1, 2);
    pool.setSlotSlice(0, 2); // unoccupied slot ignored
    pool.clearTrackSample(-1, 0);
    pool.updateTrackPlayback(-1, 0, PlaybackParams{});
    pool.setTrackModCents(-1, 0, 0, 10.0f);
    pool.setTrackModCents(0, 0, -1, 10.0f);
    pool.setTrackEnvModulation(-1, 0, engine::mod::AmpEnvField::Attack, nullptr);
    pool.setTrackEnvModulation(0, 0, static_cast<engine::mod::AmpEnvField>(99), nullptr);
    pool.setEnvParams(-1, 0, engine::mod::AmpEnvParams{}, 120.0);
    CHECK(pool.envParams(-1, 0).attack == pool.envParams(0, 0).attack);
    CHECK_FALSE(pool.stretching(-1, 0));
    CHECK(pool.playPosition(-1, 0) == -1.0f);
    CHECK(pool.position(-1, 0) == -1);
    CHECK(pool.playingSlice(-1, 0) == -1);
    pool.fillPlayPositions(0, nullptr);
    std::array<float, base::kTracks> pos{};
    pool.fillPlayPositions(-1, pos.data());
    CHECK(pos[0] == -1.0f);
    pool.releaseTrack(-1, 0, 0);
    pool.cullTrack(-1, 0);
    pool.fadeOutRack(-1, 0);
    pool.noteOff(-1, 0, -1, 0);
    pool.chokeGroup(-1, 1, 0);
    pool.chokeGroup(0, 0, 0);

    // MasterTempo without stretchBank falls back cleanly.
    OwnedSample smp(4096, 0.4f);
    PlaybackParams mt{};
    mt.stretch = StretchMode::MasterTempo;
    mt.region.length = 4096;
    const int s0 = pool.trigger(0, 0, 300, smp.buf, mt, 0.0f, -10, 1.0f, std::numeric_limits<float>::quiet_NaN());
    REQUIRE(s0 >= 0);
    pool.setSlotSlice(s0, 999);
    CHECK(pool.slotMeta(s0).slice == 127);
    pool.setSlotSlice(s0, -9);
    CHECK(pool.slotMeta(s0).slice == -1);
    pool.setTrackModCents(0, 0, 0, std::numeric_limits<float>::infinity());
    engine::mod::ModValue mv{};
    pool.setTrackEnvModulation(0, 0, engine::mod::AmpEnvField::Attack, &mv);
    pool.setTrackEnvModulation(0, 0, engine::mod::AmpEnvField::Attack, nullptr);

    // Trigger with second voice on same track to exercise multi-slot fillPlayPositions.
    PlaybackParams lenParams{};
    lenParams.region.length = 4096;
    const int s1 = pool.trigger(0, 0, 1, smp.buf, lenParams, 0.0f, 1000, 1.0f, 0.8f);
    REQUIRE(s1 >= 0);
    alignas(16) std::array<float, engine::kBlockFrames> dstL{};
    alignas(16) std::array<float, engine::kBlockFrames> dstR{};
    pool.renderTrack(0, 0, dstL.data(), dstR.data());
    pool.fillPlayPositions(0, pos.data());
    CHECK(pos[0] >= 0.0f);
    pool.setSoftVoiceCap(1);
    pool.setGatedRacksMask(1u << 1);
    const int victim = pool.allocateSlot(0, 0, 1, 0.5f, false);
    CHECK(victim >= 0);

    // Fill steal tails beyond 16 to trigger reuse/eviction and noteOff non-match/wildcard paths.
    pool.setSoftVoiceCap(16);
    pool.hardStop();
    for (int i = 0; i < 16; ++i)
    {
        NoteEvent ev{};
        ev.rack = static_cast<std::uint8_t>(i % 4);
        ev.track = static_cast<std::uint8_t>(i);
        ev.kind = NoteKind::On;
        ev.noteId = 100 + i;
        ev.velocity = 100;
        pool.trigger(ev, 2, smp.buf, lenParams, engine::mod::AmpEnvParams{}, 0.0f, i == 0);
    }
    for (int i = 0; i < 6; ++i)
    {
        NoteEvent ev{};
        ev.rack = 5;
        ev.track = static_cast<std::uint8_t>(i);
        ev.kind = NoteKind::On;
        ev.noteId = 200 + i;
        ev.velocity = 100;
        pool.trigger(ev, 0, smp.buf, lenParams, engine::mod::AmpEnvParams{}, 0.0f, false);
    }
    pool.noteOff(0, 0, 99999, 0); // non-matching noteId
    pool.noteOff(0, 0, -1, 0);    // wildcard noteId
    pool.stopPlayback(true);
    pool.stopPlayback(false);
    CHECK(pool.activeCount() == 0);
}

TEST_CASE("cov4 source bank: invalid guards, fading eviction, note sinks and voicePool delegation",
          "[engine][sources][cov4]")
{
    SourceBank bank;
    bank.prepare(44100.0, engine::kBlockFrames);
    bank.setFocusedRack(-1);
    bank.setSample(-1, 0, nullptr);
    bank.setPlayback(-1, 0, PlaybackParams{});
    bank.setSliceMap(-1, 0, nullptr);
    bank.setChokeGroup(0, 0, 999);
    bank.setChokeGroup(-1, 0, -1);
    bank.setRackType(-1, 0, TrackType::Midi);
    bank.setRackInput(-1, 0, 0);
    bank.setInstrument(-1, 0, nullptr, false);
    bank.forget(nullptr);
    CHECK(bank.fadingInstruments(-1, 0) == 0);
    CHECK(bank.playPosition(-1, 0) == -1.0f);
    CHECK(bank.position(-1, 0) == -1);
    CHECK_FALSE(bank.stretching(-1, 0));
    CHECK(bank.playingSlice(-1, 0) == -1);
    CHECK(bank.basePitchCents(-1, 0) == 0.0f);
    CHECK_FALSE(bank.sounding(-1, 0));
    bank.fillPlayPositions(0, nullptr);

    alignas(16) std::array<float, engine::kBlockFrames> l{};
    alignas(16) std::array<float, engine::kBlockFrames> r{};
    CHECK_FALSE(bank.render(-1, 0, nullptr, 0, l.data(), r.data()));
    CHECK_FALSE(bank.render(0, 0, nullptr, 0, nullptr, r.data()));

    // Fallback (no voicePool) position/fillPlayPositions/stretching/playingSlice/basePitch.
    std::array<float, base::kTracks> pos{};
    bank.fillPlayPositions(0, pos.data());
    CHECK(pos[0] == -1.0f);
    CHECK(bank.position(0, 0) == -1);
    CHECK_FALSE(bank.stretching(0, 0));
    CHECK(bank.playingSlice(0, 0) == -1);
    CHECK(bank.basePitchCents(0, 0) == 0.0f);

    // NoteSink routing and type transition.
    FakeNoteSink sink;
    bank.setRackType(0, 1, TrackType::Midi);
    bank.setNoteSink(0, 1, &sink);
    NoteEvent ne{};
    ne.rack = 0;
    ne.track = 1;
    ne.kind = NoteKind::On;
    bank.push(ne);
    CHECK(sink.pushed == 1);
    bank.setRackType(0, 1, TrackType::Thru);
    CHECK(sink.notesOff == 1);

    // Invalid push ignored.
    ne.rack = 99;
    bank.push(ne);

    // Instrument fading eviction beyond kFading + silent render returning false.
    BlockContext ctx = makeBlock(0.0, 0.1, true);
    bank.setContext(&ctx);
    bank.setRackType(0, 2, TrackType::Plugin);
    std::array<FakeInstrument, SourceBank::kFading + 2> insts{};
    insts[0].emitAudio = false;
    bank.setInstrument(0, 2, &insts[0], true);
    CHECK_FALSE(bank.render(0, 2, nullptr, 0, l.data(), r.data()));
    for (std::size_t i = 1; i < insts.size(); ++i)
        bank.setInstrument(0, 2, &insts[i], true);
    CHECK(bank.fadeForcedDrops() >= 1);
    CHECK(bank.sounding(0, 2));
    // Re-adding a fading instrument triggers forget().
    bank.setInstrument(0, 2, &insts[2], false);
    // Rendering while fading instrument produces silence covers wrote=true + false return.
    insts[2].emitAudio = true;
    for (auto& inst : insts)
        inst.emitAudio = false;
    insts[2].emitAudio = true;
    CHECK(bank.render(0, 2, nullptr, 0, l.data(), r.data()));
    bank.stopPlayback(true);
    CHECK(bank.fadingInstruments(0, 2) == 0);
}

TEST_CASE("cov4 sequencer: gate edge cases, off heap pressure, concurrent racks and recording guards",
          "[engine][sequencer][cov4]")
{
    Sequencer seq;
    NoteRouter router;
    FakeEventSink sink;
    seq.prepare(0.0); // invalid rate defaults to engine rate
    seq.setEventSink(&sink);

    PatternData pat{};
    pat.length = 0; // exercises len <= 0 fallback
    auto& cell = pat.cells[0][0];
    cell.kind = NoteKind::On;
    cell.velocity = 100;
    pat.triggerMask[0] = 1u;
    seq.install(0, 0, &pat);

    // Invalid gateFrames cases.
    NoteEvent nonOn{};
    nonOn.kind = NoteKind::Off;
    CHECK(seq.gateFrames(nonOn) == 0);
    nonOn.kind = NoteKind::On;
    CHECK(seq.gateFrames(nonOn) == 0); // not playing yet

    // Fill pending offs with gate > 0 and emit concurrent with erase & muted rack.
    seq.setGateSteps(0, 0, 128.0f);
    seq.setConcurrentRacks(true);
    seq.setEmitRacksMask(1u); // rack 0 active
    seq.setActivePattern(0, 0, 0);
    seq.collect(makeBlock(0.0, 0.25, true, 120.0, 0), makeTiming(0, 0, 0.0), router);
    seq.scheduleOff(0, 0, 10, -5, router); // at < clock_
    seq.scheduleOff(0, 0, 11, std::numeric_limits<std::int64_t>::min(), router);
    seq.clampOff(11, -100);
    seq.setEmitRacksMask(0u); // newly muted rack flush emits step 0's pending Off
    seq.collect(makeBlock(0.25, 0.5, true), makeTiming(0, 0, 0.0), router);
    CHECK(seq.eventsThisBlock() == 1);
    seq.collect(makeBlock(0.5, 0.75, true), makeTiming(0, 0, 0.0), router);
    CHECK(seq.eventsThisBlock() == 0);

    // Recording guards: disarmed, non-Pad/Midi source, repeat while stopped, slice lock, early hit.
    NoteEvent hit{};
    hit.kind = NoteKind::On;
    hit.source = NoteSource::Pad;
    hit.track = 0;
    hit.rack = 0;
    seq.onLiveHit(hit, false); // disarmed
    seq.setRecordArmed(true);
    hit.source = NoteSource::Sequencer;
    seq.onLiveHit(hit, false); // ignored source
    hit.source = NoteSource::Repeat;
    seq.collect(makeBlock(0.5, 0.5, false), makeTiming(0, 0, 0.0), router);
    seq.onLiveHit(hit, false); // repeat while stopped ignored

    // Pre-count recording and early < -1.0 rejection.
    seq.setEmitRacksMask(1u);
    seq.collect(makeBlock(-0.5, -0.4, true), makeTiming(0, 0, 0.0, true), router);
    hit.source = NoteSource::Pad;
    hit.frame = 0;
    hit.recordFrames = -2000;
    seq.onLiveHit(hit, true);

    // Erase triggers ErasedStep in concurrent mode.
    seq.setErase(0, true);
    seq.collect(makeBlock(0.0, 0.25, true), makeTiming(0, 0, 0.0), router);
    seq.setErase(0, false);

    // Force pending-off heap eviction past kMaxPendingOffs.
    for (int i = 0; i < Sequencer::kMaxPendingOffs + 8; ++i)
        seq.scheduleOff(0, i % 16, 1000 + i, seq.clock() + 10000 + i, router);
    CHECK(seq.offsForced() >= 1);

    // Stop flushes all pending offs across blocks (NoteRouter caps at kMaxEvents = 256 per block).
    for (int i = 0; i < 8 && seq.pendingOffs() > 0; ++i)
    {
        router.process();
        seq.collect(makeBlock(0.25, 0.25, false), makeTiming(0, 0, 0.0), router);
    }
    CHECK(seq.pendingOffs() == 0);
}

TEST_CASE("cov4 analog filter slot: crossfade reversals, deferred ping, hooks and error guards", "[engine][afs][cov4]")
{
    // ExternalLoop::correlate guards + reset while pinging.
    float bestVal = 0.0f;
    int bestLag = -1;
    ExternalLoop::correlate(nullptr, 64, ExternalLoop::click(), ExternalLoop::kClickLength, 0, 8, bestVal, bestLag);
    ExternalLoop loop;
    loop.prepare();
    loop.startPing();
    CHECK(loop.pinging());
    loop.reset();
    CHECK_FALSE(loop.pinging());

    AnalogFilterSlot afs;
    afs.prepare(44100.0, true);
    afs.setLoopLatencyFrames(804);
    afs.setTarget(model::AfsTargetKind::Track, 0, -1, false, false);
    afs.setTarget(model::AfsTargetKind::Track, 0, 2, true, true);
    afs.setDrive(900);

    alignas(16) std::array<float, engine::kBlockFrames> l{};
    alignas(16) std::array<float, engine::kBlockFrames> r{};
    alignas(16) std::array<float, engine::kBlockFrames> retL{};
    alignas(16) std::array<float, engine::kBlockFrames> retR{};
    std::fill(l.begin(), l.end(), 0.5f);
    std::fill(r.begin(), r.end(), 0.5f);
    std::fill(retL.begin(), retL.end(), -0.25f);
    std::fill(retR.begin(), retR.end(), -0.25f);

    // Invalid rack guards.
    CHECK(afs.keepAliveMask(-1) == 0);
    engine::mix::Hooks hooks{};
    FakeInsertHook inner;
    hooks.insert[2] = &inner;
    afs.wrapHooks(hooks, -1);

    // Enter dipping state and trigger deferred ping + Dip::Up -> Dip::Down reversal.
    afs.beginBlock(true, retL.data(), retR.data());
    afs.ping();
    afs.wrapHooks(hooks, 0);
    REQUIRE(hooks.insert[2] != nullptr);
    hooks.insert[2]->process(l.data(), r.data());
    CHECK(inner.calls == 1);
    afs.endBlock();

    // Advance through dip switch boundary into Dip::Up then reverse back to Dip::Down.
    for (int i = 0; i < 4; ++i)
    {
        afs.beginBlock(true, retL.data(), retR.data());
        afs.processAt(Route::TrackPostFx, 0, 2, l.data(), r.data());
        afs.processAt(Route::Master, 0, -1, l.data(), r.data());
        afs.endBlock();
    }
    afs.setTarget(model::AfsTargetKind::Track, 0, 2, false, true);
    afs.beginBlock(true, retL.data(), retR.data());
    afs.processAt(Route::Master, 0, -1, l.data(), r.data());
    afs.endBlock();

    // Settle loop on Rack target, then crossfade ON -> OFF -> ON to exercise driveBlend and steer().
    afs.setTarget(model::AfsTargetKind::Rack, 0, -1, true, true);
    for (int i = 0; i < 12; ++i)
    {
        afs.beginBlock(true, retL.data(), retR.data());
        afs.processAt(Route::RackPostFx, 0, -1, l.data(), r.data());
        afs.processAt(Route::Master, 0, -1, l.data(), r.data());
        afs.endBlock();
    }
    afs.setDrive(1023);
    afs.setTarget(model::AfsTargetKind::Rack, 0, -1, false, true);
    afs.beginBlock(true, retL.data(), retR.data());
    afs.processAt(Route::RackPostFx, 0, -1, l.data(), r.data());
    afs.processAt(Route::Master, 0, -1, l.data(), r.data());
    afs.endBlock();
    afs.setTarget(model::AfsTargetKind::Rack, 0, -1, true, true);
    for (int i = 0; i < 4; ++i)
    {
        afs.beginBlock(true, retL.data(), retR.data());
        afs.processAt(Route::RackPostFx, 0, -1, l.data(), r.data());
        afs.processAt(Route::Master, 0, -1, l.data(), r.data());
        afs.endBlock();
    }
    // Leave Rack unvisited so endBlock() advances drive ramp and decays OVER hold.
    for (int i = 0; i < 10; ++i)
    {
        afs.beginBlock(true, retL.data(), retR.data());
        afs.endBlock();
    }
    CHECK(std::isfinite(afs.overLevel()));
}
