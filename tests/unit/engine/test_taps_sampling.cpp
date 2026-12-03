// The sampling taps in the engine block (engine/taps/SamplingStage + LiveSampler; ported from v1
// test_sampling_engine at the stage level): REC LENGTH exactness, OFF and its 32 s limit, REC THRESHOLD with PRE-ROLL,
// PLAY with latency compensation, SOURCE RESAMPLE / mono inputs, the meters, REC QUANTIZE, drop, a replaced hub, and
// live sampling (stock and RETRO windows, MANUAL, LOOP AFTER REC's On with its locks).
#include "NoteRig.h"

#include "base/rt/RealtimeContract.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/taps/SamplingStage.h"
#include "engine/voice/PlaybackParams.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdlib>
#include <functional>
#include <memory>

using base::capture::CaptureHub;
using base::capture::LiveState;
using base::capture::RecState;
using engine::kBlockFrames;
using namespace engine::taps;

namespace
{
constexpr double kFs = 44100.0;
constexpr double kBpm = 120.0;
constexpr double kPpf = kBpm / 60.0 / kFs;                   // quarters per frame
constexpr std::int64_t kBeat = 22050;                         // frames per quarter at 120 BPM
constexpr std::int64_t kPassFrames = 4 * kBeat;               // a 16-step pattern = 4 quarters

using InputFn = std::function<void(std::int64_t frame, float& l, float& r)>;

struct Rig
{
    std::unique_ptr<engine::BlockBuffers> b = std::make_unique<engine::BlockBuffers>();
    std::unique_ptr<SamplingStage> st = std::make_unique<SamplingStage>();
    engine::seq::ScenePatternSwitcher sw;
    std::unique_ptr<notetest::Rig> notes = notetest::makeRig();
    CaptureHub* hub = nullptr;
    engine::BlockContext ctx;
    engine::BlockBuffers::Timing timing;
    std::int64_t block = 0;      // blocks run (= ring head / kBlockFrames)
    std::int64_t playFrames = 0; // transport frames since PLAY
    bool playing = false, wasPlaying = false;
    alignas(16) std::array<float, kBlockFrames> inL {}, inR {}, tapL {}, tapR {};
    InputFn input;
    const float* tap = nullptr;

    explicit Rig(double ringSeconds = 10.0)
    {
        st->prepare(kFs);
        hub = new CaptureHub();
        REQUIRE(hub->ring.allocate(static_cast<std::int64_t>(ringSeconds * kFs)));
        st->install(hub);
    }
    ~Rig()
    {
        st->install(nullptr);
        hub->release();
    }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    void step()
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            float l = 0.0f, r = 0.0f;
            if (input)
                input(block * kBlockFrames + i, l, r);
            inL[static_cast<std::size_t>(i)] = l;
            inR[static_cast<std::size_t>(i)] = r;
        }
        b->inputs.fill(nullptr);
        b->inputs[model::input::kInLineL] = inL.data();
        b->inputs[model::input::kInLineR] = inR.data();
        ctx = {};
        ctx.sampleRate = kFs;
        ctx.bpm = kBpm;
        ctx.playing = playing;
        ctx.startedThisBlock = playing && ! wasPlaying;
        ctx.stoppedThisBlock = ! playing && wasPlaying;
        ctx.ppqStart = static_cast<double>(playFrames) * kPpf;
        ctx.ppqEnd = playing ? ctx.ppqStart + kBlockFrames * kPpf : ctx.ppqStart;
        const double passQ = 4.0;
        timing.patternStartPpq = static_cast<double>(static_cast<std::int64_t>(ctx.ppqStart / passQ)) * passQ;
        st->input(*b);
        st->schedule(ctx, timing, sw, &notes->router);
        st->capture(ctx, *b, tap, tap, 0);
        wasPlaying = playing;
        if (playing)
            playFrames += kBlockFrames;
        ++block;
    }
    void run(std::int64_t blocks)
    {
        for (std::int64_t i = 0; i < blocks; ++i)
            step();
    }
    std::int64_t head() const { return hub->ring.head(); }
};
} // namespace

TEST_CASE("taps.sampling: REC LENGTH n bars is exactly n × 4 × 60 / BPM × fs frames", "[engine][taps]")
{
    Rig rig;
    rig.run(3);
    rig.st->setLengthBars(2);
    rig.st->rec(true, 1, 5);
    CHECK(rig.st->state() == RecState::Standby);
    rig.step(); // threshold OFF: starts at this block's first frame
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 3 * kBlockFrames);
    CHECK(rig.st->takeEnd() == rig.st->takeStart() + 8 * kBeat);
    CHECK(rig.hub->status.takeScene.load() == 1);
    CHECK(rig.hub->status.takeTrack.load() == 5);
    CHECK(rig.hub->status.takeBars.load() == 2);
    while (rig.st->state() == RecState::Recording)
        rig.step();
    CHECK(rig.st->state() == RecState::Done);
    CHECK(rig.head() >= rig.st->takeEnd());
    CHECK(rig.head() - kBlockFrames < rig.st->takeEnd());
    CHECK(rig.hub->status.state.load() == static_cast<int>(RecState::Done));
    CHECK(rig.hub->status.takeEnd.load() == rig.st->takeEnd());
}

TEST_CASE("taps.sampling: OFF runs until REC again (at most 32 s); a standby REC cancels", "[engine][taps]")
{
    Rig rig;
    rig.st->rec(true, 0, 0);
    rig.run(10);
    CHECK(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeEnd() == -1);
    rig.st->rec(false, 0, 0);
    rig.step();
    CHECK(rig.st->state() == RecState::Done);
    CHECK(rig.st->takeEnd() == 10 * kBlockFrames);

    // Standby (threshold, silence) then REC off: cancelled.
    rig.st->setThreshold(21);
    rig.st->rec(true, 0, 0);
    rig.run(4);
    CHECK(rig.st->state() == RecState::Standby);
    rig.st->rec(false, 0, 0);
    CHECK(rig.st->state() == RecState::Cancelled);

    // The 32 s limit of OFF.
    rig.st->setThreshold(kThresholdOff);
    rig.st->rec(true, 0, 0);
    rig.step();
    const std::int64_t start = rig.st->takeStart();
    const auto limit = static_cast<std::int64_t>(kOffSeconds * kFs);
    rig.run(limit / kBlockFrames + 1);
    CHECK(rig.st->state() == RecState::Done);
    CHECK(rig.st->takeEnd() == start + limit);
}

TEST_CASE("taps.sampling: REC THRESHOLD −40 dB starts at the first louder frame, PRE-ROLL keeps the lead-in",
          "[engine][taps]")
{
    Rig rig;
    rig.input = [](std::int64_t f, float& l, float& r) {
        l = f >= 1000 ? 0.1f : 0.005f; // −46 dB lead-in, then −20 dB
        r = 0.0f;
    };
    rig.st->setThreshold(21); // −40 dB
    rig.st->setPreRollMs(10); // 441 frames
    rig.st->rec(true, 0, 0);
    rig.run(10);
    CHECK(rig.st->state() == RecState::Standby);
    rig.run(10);
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 1000 - 441);
}

TEST_CASE("taps.sampling: REC THRESHOLD PLAY starts at the sequencer start, latency compensated", "[engine][taps]")
{
    Rig rig;
    rig.st->setThreshold(kThresholdPlay);
    rig.st->setInputLatency(100);
    rig.st->rec(true, 0, 0);
    rig.run(5);
    CHECK(rig.st->state() == RecState::Standby);
    rig.playing = true;
    rig.step();
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 5 * kBlockFrames + kBlockFrames + 100);
    CHECK(rig.st->latency() == kBlockFrames + 100);
}

TEST_CASE("taps.sampling: SOURCE RESAMPLE captures the tap exactly; LINE IN L is mono", "[engine][taps]")
{
    Rig rig;
    for (int i = 0; i < kBlockFrames; ++i)
        rig.tapL[static_cast<std::size_t>(i)] = 0.001f * static_cast<float>(i);
    rig.tap = rig.tapL.data();
    rig.input = [](std::int64_t, float& l, float& r) {
        l = 0.25f;
        r = -0.5f;
    };
    rig.st->setSource(kSourceResample);
    CHECK(rig.st->latency() == 0);
    rig.step();
    std::array<float, kBlockFrames> l {}, r {};
    REQUIRE(rig.hub->ring.read(0, kBlockFrames, l.data(), r.data()));
    CHECK(l == rig.tapL);
    CHECK(r == rig.tapL);
    // The monitored input stays the unit's LINE IN while resampling.
    CHECK(rig.b->inputL == rig.inL.data());

    rig.st->setSource(model::input::kCodeLineL);
    rig.st->rec(true, 0, 2);
    rig.step();
    REQUIRE(rig.hub->ring.read(kBlockFrames, kBlockFrames, l.data(), r.data()));
    CHECK(l[10] == 0.25f);
    CHECK(r[10] == 0.25f); // mono: L on both sides
    CHECK(rig.hub->status.takeChannels.load() == 1);
    CHECK(rig.hub->status.ringChannels.load() == 1);
    // SOURCE is locked while the take records.
    rig.st->setSource(kSourceLineIn);
    CHECK(rig.st->source() == model::input::kCodeLineL);
}

TEST_CASE("taps.sampling: a missing input records silence; the meters read the post-limiter input", "[engine][taps]")
{
    Rig rig;
    rig.input = [](std::int64_t f, float& l, float& r) { l = r = f % 2 ? 1.0f : -1.0f; };
    rig.st->setLimiter(true);
    rig.step();
    const float ceiling = std::pow(10.0f, -0.3f / 20.0f);
    CHECK(rig.hub->status.peakL.load() <= ceiling);
    CHECK(rig.hub->status.peakL.load() > 0.9f);
    CHECK(rig.hub->status.clips.load() == 1);
    CHECK(rig.hub->status.blocks.load() == 1);

    rig.st->setSource(model::input::kCodeUsbFirst); // USB 1/2: absent
    rig.step();
    CHECK(rig.b->inputL == nullptr);
    std::array<float, kBlockFrames> l {};
    l.fill(1.0f);
    REQUIRE(rig.hub->ring.read(kBlockFrames, kBlockFrames, l.data(), nullptr));
    CHECK(l[0] == 0.0f);
}

TEST_CASE("taps.sampling: REC QUANTIZE starts on the next beat boundary, latency compensated; stopped waits for PLAY",
          "[engine][taps]")
{
    Rig rig;
    rig.st->setQuantize(1); // 1 beat
    rig.st->rec(true, 0, 0);
    rig.run(4);
    CHECK(rig.st->state() == RecState::Standby); // stopped: waits
    CHECK(rig.hub->status.startInBeats.load() == -1.0f);
    rig.playing = true;
    rig.step(); // the pass start is a beat boundary
    REQUIRE(rig.st->state() == RecState::Recording);
    CHECK(rig.st->takeStart() == 4 * kBlockFrames + kBlockFrames);

    // Mid-beat: the next boundary.
    rig.st->rec(false, 0, 0);
    rig.run(2);
    rig.st->rec(true, 0, 0);
    const std::int64_t played = rig.playFrames;
    const std::int64_t nextBeat = (played / kBeat + 1) * kBeat;
    rig.step();
    CHECK(rig.st->state() == RecState::Standby);
    CHECK(static_cast<double>(rig.hub->status.startInBeats.load()) ==
          Catch::Approx(static_cast<double>(nextBeat - played) / kBeat).margin(1e-4));
    while (rig.st->state() == RecState::Standby)
        rig.step();
    const std::int64_t headAtStart = rig.head() - kBlockFrames - (rig.playFrames - kBlockFrames);
    CHECK(rig.st->takeStart() == headAtStart + nextBeat + kBlockFrames);
}

TEST_CASE("taps.sampling: drop throws the take away; another track's drop is ignored; a new hub cancels",
          "[engine][taps]")
{
    Rig rig;
    rig.st->setThreshold(21);
    rig.st->rec(true, 2, 3);
    rig.st->drop(2, 4);
    CHECK(rig.st->state() == RecState::Standby);
    rig.st->drop(2, 3);
    CHECK(rig.st->state() == RecState::Cancelled);

    rig.st->setThreshold(kThresholdOff);
    rig.st->rec(true, 2, 3);
    rig.step();
    CHECK(rig.st->state() == RecState::Recording);
    auto* other = new CaptureHub();
    REQUIRE(other->ring.allocate(kFs));
    rig.st->install(other);
    CHECK(rig.st->state() == RecState::Cancelled);
    rig.st->install(rig.hub);
    other->release();
}

TEST_CASE("taps.live: a 1-beat take starts at the pattern boundary, loops after rec with its locks", "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat
    live.setLoopAfterRec(true);
    live.arm(0, 6);
    rig.run(3);
    CHECK(live.state() == LiveState::Armed); // stopped: no boundary
    rig.playing = true;
    rig.step(); // the pass start
    REQUIRE(live.state() == LiveState::Recording);
    CHECK(live.take().start == 3 * kBlockFrames + kBlockFrames); // head + frame 0 + LINE IN latency
    CHECK(live.take().length == kBeat);
    CHECK(live.margin() == kBeat);
    CHECK(rig.hub->status.liveState.load() == static_cast<int>(LiveState::Recording));
    while (live.state() == LiveState::Recording)
        rig.step();
    CHECK(live.state() == LiveState::Done);
    CHECK(rig.head() >= live.take().start + live.take().length);

    live.takeReady(6, live.seq() + 1); // another take: ignored
    CHECK(live.state() == LiveState::Done);
    live.takeReady(6, live.seq());
    CHECK(live.state() == LiveState::LoopPending);
    // The next boundary: the pass end (PATTERN QUANTIZE).
    while (live.state() == LiveState::LoopPending)
    {
        rig.notes->router.process(); // clear the previous block's events
        rig.step();
    }
    CHECK(live.state() == LiveState::Looping);
    const auto pending = rig.notes->router.pendingEvents();
    REQUIRE(pending.size() == 1);
    const auto& e = pending[0];
    CHECK(e.track == 6);
    CHECK(e.kind == engine::notes::NoteKind::On);
    REQUIRE(e.locks != nullptr);
    namespace ls = engine::voice::lockslot;
    float v = 0.0f;
    REQUIRE(e.locks->get(ls::Start, v));
    CHECK(v == static_cast<float>(kBeat));
    REQUIRE(e.locks->get(ls::Length, v));
    CHECK(v == static_cast<float>(kBeat));
    REQUIRE(e.locks->get(ls::Loop, v));
    CHECK(v == 1.0f);
    CHECK((rig.playFrames - kBlockFrames + e.frame) % kPassFrames <= 1); // on the pass end (frame rounding)

    // NUDGE restarts the loop with the moved window; unload stops the loop triggers.
    live.setNudge(-100);
    CHECK(live.state() == LiveState::LoopPending);
    CHECK(live.take().nudge == -100);
    live.unload(6);
    CHECK(live.state() == LiveState::Done);
}

TEST_CASE("taps.live: RETRO takes the window that ends at the boundary; MANUAL runs until disarm", "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(1); // 1/2 beat
    live.setRetro(true);
    rig.playing = true;
    rig.run(kPassFrames / kBlockFrames + 4); // well past the first pass start
    live.arm(0, 1);
    while (live.state() == LiveState::Armed)
        rig.step();
    // The boundary: the second pass start, inside the last block.
    const std::int64_t blockStart = rig.playFrames - kBlockFrames;
    const auto frame = static_cast<std::int64_t>(2 * kPassFrames - blockStart);
    REQUIRE(frame >= 0);
    REQUIRE(frame < kBlockFrames);
    const std::int64_t boundaryHead = rig.head() - kBlockFrames;
    CHECK(live.take().length == kBeat / 2);
    CHECK(std::llabs(live.take().start - (boundaryHead + frame + kBlockFrames - kBeat / 2)) <= 1);
    rig.run(2);
    CHECK(live.state() == LiveState::Done);

    // MANUAL (not RETRO): the take ends at disarm.
    live.setRetro(false);
    live.setLengthIndex(kLiveManual);
    rig.sw.setUnit(engine::seq::SwitchUnit::Off); // OFF: starts now
    live.arm(0, 2);
    rig.step();
    REQUIRE(live.state() == LiveState::Recording);
    rig.run(100);
    live.disarm();
    rig.step();
    CHECK(live.state() == LiveState::Done);
    CHECK(live.take().length == 101 * kBlockFrames); // the start lags one block (the LINE IN latency)
    CHECK(static_cast<double>(rig.hub->status.liveBars.load()) ==
          Catch::Approx(101.0 * kBlockFrames / kBeat / 4.0).margin(1e-4));
}

TEST_CASE("taps.sampling: the per-block calls do not allocate", "[engine][taps][rt]")
{
    Rig rig;
    rig.st->live().setMode(true);
    rig.st->live().arm(0, 0);
    rig.st->setThreshold(21);
    rig.st->rec(true, 0, 0);
    rig.input = [](std::int64_t f, float& l, float& r) { l = r = f > 3000 ? 0.5f : 0.0f; };
    rig.playing = true;
    rig.step(); // std::function's first call may set up nothing, but keep it outside the scope anyway
    base::rt::ScopedRealtimeThread rt;
    for (int i = 0; i < 200; ++i)
    {
        rig.st->input(*rig.b);
        rig.st->schedule(rig.ctx, rig.timing, rig.sw, &rig.notes->router);
        rig.st->capture(rig.ctx, *rig.b, nullptr, nullptr, 0);
    }
    CHECK(rig.hub->status.blocks.load() == 201);
}

TEST_CASE("taps.live: synced overdub arms at boundary, locks SOURCE, captures exact length, and cancels cleanly",
          "[engine][taps]")
{
    Rig rig;
    auto& live = rig.st->live();
    live.prepare(kFs);
    live.setMode(true);
    live.setLengthIndex(2); // 1 beat = 22050 frames at 120 BPM
    live.setLoopAfterRec(true);

    // Preconditions: cannot overdub without an active take.
    live.overdub(true, 0, 3);
    CHECK_FALSE(live.overdubArmed());

    // Capture base take on (scene 0, track 3).
    rig.sw.setUnit(engine::seq::SwitchUnit::Off);
    live.arm(0, 3);
    rig.playing = true;
    rig.step();
    REQUIRE(live.state() == LiveState::Recording);
    while (live.state() == LiveState::Recording)
        rig.step();
    REQUIRE(live.state() == LiveState::Done);
    const auto baseLen = live.take().length;
    REQUIRE(baseLen == kBeat);

    // Wrong scene or track is ignored; RETRO mode refuses overdub.
    live.overdub(true, 1, 3);
    CHECK_FALSE(live.overdubArmed());
    live.overdub(true, 0, 4);
    CHECK_FALSE(live.overdubArmed());
    live.setRetro(true);
    live.overdub(true, 0, 3);
    CHECK_FALSE(live.overdubArmed());
    live.setRetro(false);

    // Arm loop playback first so we test overdub from LiveState::Looping.
    live.takeReady(3, live.seq());
    REQUIRE(live.state() == LiveState::LoopPending);
    rig.notes->router.process();
    rig.step();
    REQUIRE(live.state() == LiveState::Looping);

    // Arm overdub with pattern-quantized boundary.
    rig.sw.setUnit(engine::seq::SwitchUnit::Pattern);
    live.overdub(true, 0, 3);
    CHECK(live.overdubArmed());
    rig.notes->router.process();
    rig.step();
    CHECK(rig.hub->status.liveOverdub.load() == 1);

    // Disarm before boundary cancels armed overdub.
    live.overdub(false, 0, 3);
    CHECK_FALSE(live.overdubArmed());
    CHECK(live.state() == LiveState::Looping);

    // Re-arm and run to the pattern boundary.
    live.overdub(true, 0, 3);
    REQUIRE(live.overdubArmed());
    while (live.state() != LiveState::Overdub)
    {
        rig.notes->router.process();
        rig.step();
    }
    CHECK_FALSE(live.overdubArmed());
    CHECK(live.capturing());
    CHECK(rig.hub->status.liveState.load() == static_cast<int>(LiveState::Overdub));
    CHECK(rig.hub->status.liveOverdub.load() == 1);
    CHECK(live.take().length == baseLen);

    // SOURCE is locked while LiveSampler is in Overdub (SMP-001).
    const int initialSource = rig.st->source();
    rig.st->setSource(kSourceResample);
    CHECK(rig.st->source() == initialSource);

    const std::uint32_t seqBefore = live.seq();
    while (live.state() == LiveState::Overdub)
    {
        rig.notes->router.process();
        rig.step();
    }
    CHECK(live.state() == LiveState::Done);
    CHECK(live.seq() == seqBefore + 1);
    CHECK(rig.hub->status.liveOverdub.load() == 1);
    CHECK(rig.hub->status.liveState.load() == static_cast<int>(LiveState::Done));
    CHECK(rig.head() >= live.take().start + live.take().length);

    // SOURCE unlocks once Overdub completes.
    rig.st->setSource(kSourceResample);
    CHECK(rig.st->source() == kSourceResample);

    // Disarm during Overdub restores previous state cleanly.
    live.takeReady(3, live.seq());
    while (live.state() == LiveState::LoopPending)
    {
        rig.notes->router.process();
        rig.step();
    }
    REQUIRE(live.state() == LiveState::Looping);
    live.overdub(true, 0, 3);
    while (live.state() != LiveState::Overdub)
    {
        rig.notes->router.process();
        rig.step();
    }
    live.disarm();
    CHECK(live.state() == LiveState::Looping);
    CHECK_FALSE(live.capturing());
}

TEST_CASE("taps.live: RETRO, Overdub, computeLoopCrossfadeFrames and blendOverdubLayer are RT-safe",
          "[engine][taps][rt]")
{
    // Loop seam crossfade frame calculation: clamp(round(fs * 0.003), 64, 256).
    CHECK(computeLoopCrossfadeFrames(44100.0) == 132);
    CHECK(computeLoopCrossfadeFrames(48000.0) == 144);
    CHECK(computeLoopCrossfadeFrames(0.0) == kMinLoopCrossfadeFrames);
    CHECK(computeLoopCrossfadeFrames(8000.0) == kMinLoopCrossfadeFrames);
    CHECK(computeLoopCrossfadeFrames(192000.0) == kMaxLoopCrossfadeFrames);

    // blendOverdubLayer boundary crossfade + soft-clip safety.
    constexpr int kFrames = 512;
    const int fade = computeLoopCrossfadeFrames(44100.0); // 132
    std::array<float, kFrames> base {};
    std::array<float, kFrames> overdub {};
    std::array<float, kFrames> dst {};
    base.fill(0.25f);
    overdub.fill(0.5f);
    blendOverdubLayer(base.data(), overdub.data(), dst.data(), kFrames, fade);
    // At exact loop seam edges i=0 and i=kFrames-1, cosine fade weight is 0 -> base continuity preserved.
    CHECK(dst[0] == Catch::Approx(0.25f).margin(1e-6f));
    CHECK(dst[kFrames - 1] == Catch::Approx(0.25f).margin(1e-6f));
    // Mid-fade rises smoothly; interior has full sum (0.25 + 0.5 = 0.75 <= kKnee).
    CHECK(dst[fade / 2] == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(dst[kFrames / 2] == Catch::Approx(0.75f).margin(1e-6f));

    // Soft-clip safety: extreme sum (+2.0 / -2.0) shapes smoothly inside (-1.0, +1.0).
    base.fill(1.0f);
    overdub.fill(1.0f);
    blendOverdubLayer(base.data(), overdub.data(), dst.data(), kFrames, 64);
    CHECK(dst[kFrames / 2] > 0.75f);
    CHECK(dst[kFrames / 2] < 1.0f);
    base.fill(-1.0f);
    overdub.fill(-1.0f);
    blendOverdubLayer(base.data(), overdub.data(), dst.data(), kFrames, 64);
    CHECK(dst[kFrames / 2] < -0.75f);
    CHECK(dst[kFrames / 2] > -1.0f);

    // Null base mixes overdub against silence; invalid args safely no-op.
    blendOverdubLayer(nullptr, overdub.data(), dst.data(), kFrames, 64);
    CHECK(dst[0] == Catch::Approx(0.0f).margin(1e-6f));
    CHECK(dst[kFrames / 2] < -0.75f);
    blendOverdubLayer(base.data(), nullptr, dst.data(), kFrames, 64);
    blendOverdubLayer(base.data(), overdub.data(), nullptr, kFrames, 64);
    blendOverdubLayer(base.data(), overdub.data(), dst.data(), 0, 64);

    // RT-safety under ScopedRealtimeThread for both RETRO and Overdub + blendOverdubLayer.
    Rig rig;
    auto& live = rig.st->live();
    live.setMode(true);
    live.setLengthIndex(0); // 1/4 beat = 5513 frames
    rig.playing = true;
    rig.sw.setUnit(engine::seq::SwitchUnit::Off);
    rig.run(128); // pre-fill ring so RETRO window [end - length, end) is fully populated

    {
        base::rt::ScopedRealtimeThread rt;
        live.setRetro(true);
        live.arm(0, 1);
        for (int i = 0; i < 4; ++i)
        {
            rig.st->input(*rig.b);
            rig.st->schedule(rig.ctx, rig.timing, rig.sw, &rig.notes->router);
            rig.st->capture(rig.ctx, *rig.b, nullptr, nullptr, 0);
            rig.playFrames += kBlockFrames;
            rig.ctx.ppqStart = static_cast<double>(rig.playFrames) * kPpf;
            rig.ctx.ppqEnd = rig.ctx.ppqStart + kBlockFrames * kPpf;
            ++rig.block;
        }
        live.setRetro(false);
        live.arm(0, 1);
        for (int i = 0; i < 60; ++i)
        {
            rig.st->input(*rig.b);
            rig.st->schedule(rig.ctx, rig.timing, rig.sw, &rig.notes->router);
            rig.st->capture(rig.ctx, *rig.b, nullptr, nullptr, 0);
            rig.playFrames += kBlockFrames;
            rig.ctx.ppqStart = static_cast<double>(rig.playFrames) * kPpf;
            rig.ctx.ppqEnd = rig.ctx.ppqStart + kBlockFrames * kPpf;
            ++rig.block;
            if (live.state() == LiveState::Done)
                break;
        }
        live.overdub(true, 0, 1);
        for (int i = 0; i < 60; ++i)
        {
            rig.st->input(*rig.b);
            rig.st->schedule(rig.ctx, rig.timing, rig.sw, &rig.notes->router);
            rig.st->capture(rig.ctx, *rig.b, nullptr, nullptr, 0);
            rig.playFrames += kBlockFrames;
            rig.ctx.ppqStart = static_cast<double>(rig.playFrames) * kPpf;
            rig.ctx.ppqEnd = rig.ctx.ppqStart + kBlockFrames * kPpf;
            ++rig.block;
            if (live.state() == LiveState::Done)
                break;
        }
        (void) computeLoopCrossfadeFrames(44100.0);
        blendOverdubLayer(base.data(), overdub.data(), dst.data(), kFrames, fade);
    }
    CHECK(live.state() == LiveState::Done);
}
