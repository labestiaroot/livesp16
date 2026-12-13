// Forensic regression tests for PR-MR-05 Multi-Rack hardening seams:
//   P0-1 (M-MR-09 killer): OnDemand 462-slot physical lifecycle on non-focused Rack & mid-flight focus switch guard.
//   P0-2 (M-MR-11 killer): Project-global Send A / Send B / Master / fxMode edits when focusedRack != currentScene().
//   P2: EngineBridge::drain() chronological merge-drain (Msg before Note & Note before Msg in same audio block).
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/GainLaw.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/EngineMsg.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotState.h"
#include "engine/notes/NoteEvent.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "model/InputCodes.h"
#include "model/Project.h"
#include "params/Params.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <span>
#include <thread>
#include <vector>

namespace
{
using engine::AudioIO;
using engine::Engine;
using engine::EngineConfig;
using engine::bridge::ControlId;
using engine::bridge::EngineBridge;
using engine::bridge::FxMsg;
using engine::bridge::FxOp;
using engine::bridge::SwitchMsg;
using engine::bridge::SwitchOp;
using namespace engine::fxbank;

struct EngineRig
{
    std::unique_ptr<Engine> e = std::make_unique<Engine>();
    std::unique_ptr<EngineBridge> bridge;
    std::array<float, base::kBlockFrames> inL {}, inR {};
    std::vector<std::vector<float>> outBufs;
    std::array<float*, Engine::kOutputs> outPtrs {};

    explicit EngineRig(::fx::Instances instances = ::fx::Instances::AllTypes)
        : outBufs(Engine::kOutputs, std::vector<float>(base::kBlockFrames, 0.0f))
    {
        EngineConfig cfg;
        cfg.fxInstances = instances;
        e->prepare(cfg);
        bridge = std::make_unique<EngineBridge>(*e);
        for (int c = 0; c < Engine::kOutputs; ++c)
            outPtrs[static_cast<std::size_t>(c)] = outBufs[static_cast<std::size_t>(c)].data();
    }

    float renderBlock(float lineSample = 0.0f)
    {
        inL.fill(lineSample);
        inR.fill(lineSample);
        std::array<const float*, 2> ins {inL.data(), inR.data()};
        AudioIO io;
        io.in = ins.data();
        io.numIn = 2;
        io.out = outPtrs.data();
        io.numOut = Engine::kOutputs;
        io.frames = base::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
        float peak = 0.0f;
        for (float v : outBufs[0])
            peak = std::max(peak, std::fabs(v));
        return peak;
    }

    void pumpCollect(int blocks = 4)
    {
        for (int i = 0; i < blocks; ++i)
        {
            renderBlock(0.0f);
            bridge->collect();
        }
    }
};
} // namespace

TEST_CASE("P0-1 (M-MR-09): OnDemand 462-slot physical lifecycle on non-focused Rack & mid-flight focus switch",
          "[engine][fx][multirack][p0-1][m-mr-09]")
{
    EngineRig rig(::fx::Instances::OnDemand);
    auto& e = *rig.e;
    auto& bridge = *rig.bridge;

    const int distType = fx::typeIndexOf(e.fx().types(fx::SlotKind::Insert), "distortion");
    const int filterType = fx::typeIndexOf(e.fx().types(fx::SlotKind::Insert), "filter");
    REQUIRE(distType >= 0);
    REQUIRE(filterType >= 0);

    // Keep UI focus on Rack 0 (currentScene == 0, focusedRack == 0).
    REQUIRE(e.currentScene() == 0);
    REQUIRE(e.focusedRack() == 0);

    // Enable Rack 5 Track 0 as a THRU line track with Distortion in unit 0.
    model::Project proj {};
    proj.scenes[5].tracks[0].type = model::TrackType::Thru;
    proj.scenes[5].tracks[0].inputSource = model::input::kCodeLine;
    proj.scenes[5].tracks[0].volume = 100;
    proj.scenes[5].tracks[0].insertFx[0].type = model::EffectType::Distortion;
    proj.scenes[5].tracks[0].insertFx[0].params[0] = 0.9; // drive
    proj.scenes[5].tracks[0].insertFx[0].params[5] = 1.0; // 100% wet

    auto img5Dry = engine::scene::buildSceneImage(proj, 5, e.fx());
    img5Dry->fx.slot[0].type = -1; // measure dry Rack 5 baseline first
    REQUIRE(bridge.install(engine::bridge::InstallKind::Scene, 5, 0, std::move(img5Dry)));
    rig.pumpCollect(4);

    // Warm up line input delay (1 block latency in AudioIO) and measure dry Rack 5 output.
    rig.renderBlock(0.25f);
    const float dryPeak = rig.renderBlock(0.25f);
    REQUIRE(dryPeak == Catch::Approx(0.25f).margin(1e-4f));
    CHECK(e.fx().trackChainFor(5, 0) == -1);
    CHECK(e.fx().trackChainFor(0, 0) == -1);

    // Install Distortion on Rack 5 Track 0 while UI focus remains on Rack 0.
    auto img5Wet = engine::scene::buildSceneImage(proj, 5, e.fx());
    REQUIRE(bridge.install(engine::bridge::InstallKind::Scene, 5, 0, std::move(img5Wet)));
    for (int k = 0; k < 8; ++k)
    {
        rig.renderBlock(0.25f);
        bridge.collect(); // calls serviceFx() -> sends InstallKind::FxInstance for Rack 5 physical slot
    }
    REQUIRE(e.currentScene() == 0);
    REQUIRE(e.focusedRack() == 0);
    const int phys5 = e.fx().insertSlotForRack(5, 0, 0);
    REQUIRE(phys5 >= 0);
    CHECK(e.fx().trackChainFor(0, 0) == -1); // Rack 0 untouched
    CHECK(e.fx().physicalSlot(phys5).current() == distType);
    CHECK(((e.fx().physicalSlot(phys5).presentMask() >> distType) & 1u) != 0u);
    CHECK_FALSE(e.fx().insertIdle(5, 0));

    // Confirm Rack 5 audio is actively processed by Distortion without changing UI focus.
    float wetPeak = 0.0f;
    for (int k = 0; k < 6; ++k)
        wetPeak = rig.renderBlock(0.25f);
    CHECK(wetPeak != Catch::Approx(dryPeak).margin(1e-3f));

    // Sub-test 1b: Mid-flight focus switch race on direct physical FxInstance install.
    // Request MultiModeFilter on Rack 5 Track 0 unit 1 while focus is Rack 0 -> serviceFx() posts FxInstance
    // targeting phys5_u1 -> switch focus to Rack 3 BEFORE drain() -> adoptPhysical() MUST install only in Rack 5!
    REQUIRE(bridge.post(FxMsg {FxOp::Type, 5, static_cast<std::uint8_t>(insertSlot(0, 1)),
                               static_cast<std::int8_t>(filterType), 0, 0.0f}));
    rig.renderBlock(0.0f); // allocates/updates Rack 5 Track 0 unit 1, sets missing() = filterType
    const int phys5u1 = e.fx().insertSlotForRack(5, 0, 1);
    REQUIRE(phys5u1 >= 0);
    REQUIRE(e.fx().physicalSlot(phys5u1).missing() == filterType);
    REQUIRE(bridge.serviceFx() >= 1); // posts InstallKind::FxInstance(phys5u1, filterType) into SPSC queue

    // Switch focus mid-flight BEFORE draining the queued FxInstance!
    REQUIRE(bridge.control(ControlId::FocusedRack, 0.0f, false, 3));
    rig.renderBlock(0.0f); // drain() applies FxInstance, then FocusedRack=3 (or vice versa)
    CHECK(e.focusedRack() == 3);
    CHECK(((e.fx().physicalSlot(phys5u1).presentMask() >> filterType) & 1u) != 0u);
    CHECK(e.fx().trackChainFor(3, 0) == -1);
    CHECK(e.fx().trackChainFor(0, 0) == -1);

    // Sub-test 1c: Mid-flight focus switch race on unallocated-track tagged (0x8000) prefetchFxScene().
    proj.scenes[5].tracks[1].insertFx[0].type = model::EffectType::Chorus;
    auto img5Ch = engine::scene::buildSceneImage(proj, 5, e.fx());
    const int chorusType = img5Ch->fx.slot[static_cast<std::size_t>(insertSlot(1, 0))].type;
    REQUIRE(chorusType >= 0);
    REQUIRE(e.fx().trackChainFor(5, 1) == -1);
    REQUIRE(bridge.prefetchFxScene(img5Ch->fx) >= 1); // posts 0x8000 | (5<<8) | insertSlot(1,0)
    REQUIRE(bridge.control(ControlId::FocusedRack, 0.0f, false, 2)); // switch focus to Rack 2 mid-flight!
    REQUIRE(bridge.install(engine::bridge::InstallKind::Scene, 5, 0, std::move(img5Ch)));
    rig.renderBlock(0.0f);
    CHECK(e.focusedRack() == 2);
    const int phys5t1 = e.fx().insertSlotForRack(5, 1, 0);
    REQUIRE(phys5t1 >= 0);
    CHECK(((e.fx().physicalSlot(phys5t1).presentMask() >> chorusType) & 1u) != 0u);
    CHECK(e.fx().trackChainFor(2, 1) == -1); // zero cross-rack mis-adoption into focused Rack 2!
    CHECK(e.fx().trackChainFor(0, 1) == -1);
}

TEST_CASE("P0-2 (M-MR-11): Project-global Send A / Send B / Master / fxMode apply even when focusedRack != currentScene",
          "[engine][fx][multirack][p0-2][m-mr-11]")
{
    EngineRig rig(::fx::Instances::AllTypes);
    auto& e = *rig.e;
    auto& bridge = *rig.bridge;

    const int sendDelay = fx::typeIndexOf(e.fx().types(fx::SlotKind::Send), "delayBus");
    const int reverb = fx::typeIndexOf(e.fx().types(fx::SlotKind::Send), "reverb");
    const int comp = fx::typeIndexOf(e.fx().types(fx::SlotKind::Master), "compressor");
    REQUIRE(sendDelay >= 0);
    REQUIRE(reverb >= 0);
    REQUIRE(comp >= 0);

    // Active scene is 0, UI focus is Rack 4, and FxMsg targets scene 3 (!= currentScene() and != focusedRack()).
    REQUIRE(bridge.control(ControlId::FocusedRack, 0.0f, false, 4));
    rig.renderBlock(0.0f);
    REQUIRE(e.currentScene() == 0);
    REQUIRE(e.focusedRack() == 4);

    // Send A (160), Send B (164), and Master (168) edits addressed with scene=3 take effect immediately!
    const int sA = sendASlot(0);
    const int sB = sendBSlot(0);
    const int sM = masterSlot(0);
    REQUIRE(bridge.post(FxMsg {FxOp::Type, 3, static_cast<std::uint8_t>(sA), static_cast<std::int8_t>(sendDelay), 0, 0.0f}));
    REQUIRE(bridge.post(FxMsg {FxOp::Type, 3, static_cast<std::uint8_t>(sB), static_cast<std::int8_t>(reverb), 0, 0.0f}));
    REQUIRE(bridge.post(FxMsg {FxOp::Type, 3, static_cast<std::uint8_t>(sM), static_cast<std::int8_t>(comp), 0, 0.0f}));
    REQUIRE(bridge.post(FxMsg {FxOp::Knob, 3, static_cast<std::uint8_t>(sA), static_cast<std::int8_t>(sendDelay), 5, 0.85f}));
    REQUIRE(bridge.post(FxMsg {FxOp::Knob, 3, static_cast<std::uint8_t>(sB), static_cast<std::int8_t>(reverb), 5, 0.75f}));
    REQUIRE(bridge.post(FxMsg {FxOp::Knob, 3, static_cast<std::uint8_t>(sM), static_cast<std::int8_t>(comp), 4, 0.60f}));
    REQUIRE(bridge.post(FxMsg {FxOp::Option, 3, static_cast<std::uint8_t>(sM), static_cast<std::int8_t>(comp), 0, 1.0f}));
    REQUIRE(bridge.post(FxMsg {FxOp::Bypass, 3, static_cast<std::uint8_t>(sB), static_cast<std::int8_t>(reverb), 0, 1.0f}));
    REQUIRE(bridge.setFxSidechain(3, sM, {model::BusKind::Track, 2, model::SidechainTap::PostFader, 5}));
    rig.renderBlock(0.0f);

    CHECK(e.fx().physicalSlot(sparseSendASlot(0)).pending() == sendDelay);
    CHECK(e.fx().physicalSlot(sparseSendBSlot(0)).pending() == reverb);
    CHECK(e.fx().physicalSlot(sparseMasterSlot(0)).pending() == comp);
    CHECK(e.fx().stored(sA, sendDelay, 5) == Catch::Approx(0.85f));
    CHECK(e.fx().stored(sB, reverb, 5) == Catch::Approx(0.75f));
    CHECK(e.fx().stored(sM, comp, 4) == Catch::Approx(0.60f));
    CHECK(e.fx().physicalSlot(sparseSendBSlot(0)).bypassed());
    CHECK(e.fx().sidechain(sM) == model::SidechainSource {model::BusKind::Track, 2, model::SidechainTap::PostFader, 5});
    // Mirrored across all scene snapshots so subsequent activateScene() never reverts them.
    CHECK(e.fxScene(0).slot[static_cast<std::size_t>(sA)].type == sendDelay);
    CHECK(e.fxScene(0).slot[static_cast<std::size_t>(sB)].type == reverb);
    CHECK(e.fxScene(0).slot[static_cast<std::size_t>(sM)].type == comp);

    // Unbypass Send B, set fxMode = Send (disables Master, keeps Send A + Send B active), and verify live audio!
    REQUIRE(bridge.post(FxMsg {FxOp::Bypass, 3, static_cast<std::uint8_t>(sB), static_cast<std::int8_t>(reverb), 0, 0.0f}));
    REQUIRE(bridge.setParam(params::ParamId::RoutingFxMode, base::Scope::project(),
                            static_cast<float>(model::FxMode::Send)));
    rig.renderBlock(0.0f);
    CHECK(e.fx().fxMode() == ::fx::FxMode::Send);
    CHECK(e.fx().physicalSlot(sparseMasterSlot(0)).disabled());
    CHECK_FALSE(e.fx().physicalSlot(sparseSendASlot(0)).disabled());
    CHECK_FALSE(e.fx().physicalSlot(sparseSendBSlot(0)).disabled());

    // Switch back to Both and feed Rack 0 Track 0 THRU into Send B -> verify wet Send B return reaches master output!
    REQUIRE(bridge.setParam(params::ParamId::RoutingFxMode, base::Scope::project(),
                            static_cast<float>(model::FxMode::Both)));
    REQUIRE(bridge.setParam(params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            static_cast<float>(model::TrackType::Thru)));
    REQUIRE(bridge.setParam(params::ParamId::TrackInput, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            static_cast<float>(model::input::kCodeLine)));
    REQUIRE(bridge.setParam(params::ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            0.0f)); // silence dry strip so only Send B return reaches master
    REQUIRE(bridge.setParam(params::ParamId::SendAmountB, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            127.0f));
    float peak = 0.0f;
    for (int k = 0; k < 12; ++k)
        peak = std::max(peak, rig.renderBlock(0.5f));
    CHECK(peak > 0.01f);
}

TEST_CASE("P2: EngineBridge::drain applies Msg strictly before Note posted later in the same audio block",
          "[engine][bridge][p2]")
{
    // Queue Pitch/Volume Msg BEFORE a Note in the same block -> Note renders with the new param!
    dsp::SampleBuffer* rawBuf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(rawBuf != nullptr);
    struct SampleCleanup
    {
        dsp::SampleBuffer* b;
        ~SampleCleanup() { dsp::freeSampleBuffer(b); }
    } cleanup {rawBuf};
    float* ch = dsp::writableChannel(rawBuf, 0);
    for (int i = 0; i < rawBuf->frames; ++i)
        ch[i] = 1.0f;

    EngineRig rig;
    auto& bridge = *rig.bridge;

    REQUIRE(bridge.installSample(0, 0, rawBuf));
    REQUIRE(bridge.setParam(params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            static_cast<float>(model::TrackType::Sample)));
    rig.renderBlock(0.0f);

    // Silence Track 0 volume first, then in ONE single block queue Volume=100 IMMEDIATELY BEFORE LiveNote!
    REQUIRE(bridge.setParam(params::ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            0.0f));
    for (int k = 0; k < 4; ++k)
        rig.renderBlock(0.0f);

    // Same block: Msg(TrackVolume=100) then LiveNote(On) -> volume 100 ramp starts before/with the note, audible immediately!
    REQUIRE(bridge.setParam(params::ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            100.0f));
    engine::notes::LiveNote n;
    n.rack = 0;
    n.track = 0;
    n.key = 60;
    n.velocity = 127;
    n.kind = engine::notes::NoteKind::On;
    REQUIRE(bridge.postNote(n));
    const float peakFirstBlock = rig.renderBlock(0.0f);
    CHECK(peakFirstBlock > 0.0f);

    // Switch Track 2 Output from Out34 -> Main in ONE block strictly BEFORE LiveNote on Track 2!
    REQUIRE(bridge.installSample(0, 2, rawBuf));
    REQUIRE(bridge.setParam(params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {2}),
                            static_cast<float>(model::TrackType::Sample)));
    REQUIRE(bridge.setParam(params::ParamId::TrackOutput, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {2}),
                            static_cast<float>(model::OutputAssign::Out34)));
    rig.renderBlock(0.0f);
    // Mute Track 0 completely so Main output measures Track 2 alone.
    REQUIRE(bridge.setParam(params::ParamId::TrackVolume, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                            0.0f));
    for (int k = 0; k < 4; ++k)
        rig.renderBlock(0.0f);

    // In ONE block: switch Track 2 Output from Out34 -> Main, then immediately post LiveNote on Track 2!
    REQUIRE(bridge.setParam(params::ParamId::TrackOutput, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {2}),
                            static_cast<float>(model::OutputAssign::Master)));
    engine::notes::LiveNote n2;
    n2.rack = 0;
    n2.track = 2;
    n2.key = 60;
    n2.velocity = 127;
    n2.kind = engine::notes::NoteKind::On;
    REQUIRE(bridge.postNote(n2));
    const float mainPeak = rig.renderBlock(0.0f);
    CHECK(mainPeak == Catch::Approx(1.0f).margin(1e-4f));
    float out34Peak = 0.0f;
    for (float v : rig.outBufs[2])
        out34Peak = std::max(out34Peak, std::fabs(v));
    CHECK(out34Peak == 0.0f); // Msg applied strictly before Note: zero leakage to Out34!
}

TEST_CASE("E1C4.T4.1: asymmetric 1-heavy + 3-light flattened ForkJoin bit-exact over 64 blocks",
          "[engine][forkjoin][e1c4][t4.1]")
{
    voicetest::TestBuffer sample(voicetest::sine(8192, 330.0, voicetest::kRate, 0.3f),
                                 voicetest::sine(8192, 440.0, voicetest::kRate, 0.3f));

    auto setupAsymmetric = [&](engine::parallel::ForkJoin* fj) {
        auto e = std::make_unique<Engine>();
        EngineConfig cfg;
        e->prepare(cfg);
        if (fj != nullptr)
            e->setForkJoin(fj);

        const int delayType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "delay");
        const int reverbType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "reverb");
        REQUIRE(delayType >= 0);
        REQUIRE(reverbType >= 0);

        for (int t = 0; t < 8; ++t)
        {
            dsp::retain(sample.get());
            e->setSample(0, t, sample.get());
            engine::mix::StripParams sp;
            sp.volume = static_cast<std::uint8_t>(85 + (t * 3) % 30);
            sp.pan = static_cast<std::int8_t>((t * 9) % 121 - 60);
            e->mixer().setStrip(0, t, sp, 0);
            e->mixer().setTrackRackBus(0, t, 0);
        }
        engine::mix::RackBusParams heavyRp;
        heavyRp.volume = 100;
        e->mixer().setRackBus(0, 0, heavyRp, 0);
        e->setFxType(0, engine::fxbank::insertSlot(0, 0), delayType);
        e->setFxType(0, engine::fxbank::insertSlot(3, 0), reverbType);
        e->setFxType(0, engine::fxbank::insertSlot(5, 1), delayType);

        for (int r = 1; r <= 3; ++r)
        {
            dsp::retain(sample.get());
            e->setSample(r, 0, sample.get());
            engine::mix::StripParams sp;
            sp.volume = 90;
            e->mixer().setStrip(r, 0, sp, 0);
            e->mixer().setTrackRackBus(r, 0, r);
            engine::mix::RackBusParams rp;
            rp.volume = 95;
            e->mixer().setRackBus(r, r, rp, 0);
        }
        e->mixer().prepare(voicetest::kRate, engine::kBlockFrames);
        return e;
    };

    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    auto single = setupAsymmetric(nullptr);
    auto dual = setupAsymmetric(&fj);

    std::array<float, engine::kBlockFrames> inL {}, inR {}, outAL {}, outAR {}, outBL {}, outBR {};
    for (int blk = 0; blk < 64; ++blk)
    {
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            const float v = 0.1f * static_cast<float>(std::sin(0.01 * static_cast<double>(blk * engine::kBlockFrames + i)));
            inL[static_cast<std::size_t>(i)] = v;
            inR[static_cast<std::size_t>(i)] = v;
        }
        for (int t = 0; t < 8; ++t)
        {
            if ((blk + t) % 4 == 0)
            {
                for (Engine* e : {single.get(), dual.get()})
                {
                    engine::notes::NoteEvent ev {};
                    ev.rack = 0;
                    ev.track = static_cast<std::uint8_t>(t);
                    ev.velocity = static_cast<std::uint8_t>(90 + (t % 30));
                    ev.kind = engine::notes::NoteKind::On;
                    ev.source = engine::notes::NoteSource::Sequencer;
                    ev.frame = static_cast<std::uint8_t>((blk * 7 + t * 5) % engine::kBlockFrames);
                    REQUIRE(e->router().push(ev));
                }
            }
        }
        for (int r = 1; r <= 3; ++r)
        {
            if ((blk + r) % 16 == 0)
            {
                for (Engine* e : {single.get(), dual.get()})
                {
                    engine::notes::NoteEvent ev {};
                    ev.rack = static_cast<std::uint8_t>(r);
                    ev.track = 0;
                    ev.velocity = 100;
                    ev.kind = engine::notes::NoteKind::On;
                    ev.source = engine::notes::NoteSource::Sequencer;
                    ev.frame = static_cast<std::uint8_t>((blk * 3 + r * 11) % engine::kBlockFrames);
                    REQUIRE(e->router().push(ev));
                }
            }
        }

        auto runOne = [&](Engine& e, std::array<float, engine::kBlockFrames>& oL,
                          std::array<float, engine::kBlockFrames>& oR) {
            std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
            std::array<float*, Engine::kOutputs> outPtrs {};
            outPtrs[0] = oL.data();
            outPtrs[1] = oR.data();
            AudioIO io;
            io.in = inPtrs.data();
            io.numIn = 2;
            io.out = outPtrs.data();
            io.numOut = Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        };
        runOne(*single, outAL, outAR);
        runOne(*dual, outBL, outBR);

        INFO("block " << blk);
        REQUIRE(std::memcmp(outAL.data(), outBL.data(), sizeof(float) * engine::kBlockFrames) == 0);
        REQUIRE(std::memcmp(outAR.data(), outBR.data(), sizeof(float) * engine::kBlockFrames) == 0);
        REQUIRE(single->buffers().activeTracks == dual->buffers().activeTracks);
        REQUIRE(single->buffers().activeRacksMask == dual->buffers().activeRacksMask);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            REQUIRE(std::isfinite(outAL[static_cast<std::size_t>(i)]));
            REQUIRE(std::isfinite(outAR[static_cast<std::size_t>(i)]));
            REQUIRE(std::isfinite(outBL[static_cast<std::size_t>(i)]));
            REQUIRE(std::isfinite(outBR[static_cast<std::size_t>(i)]));
        }
    }
    CHECK(fj.forks() > 0u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    for (int t = 0; t < 8; ++t)
    {
        single->setSample(0, t, nullptr);
        dual->setSample(0, t, nullptr);
    }
    for (int r = 1; r <= 3; ++r)
    {
        single->setSample(r, 0, nullptr);
        dual->setSample(r, 0, nullptr);
    }
    fj.stop();
    helper.join();
}

TEST_CASE("E1C4.T4.3A: 16 racks idle-sleep then double-unmute trigger burst on beat 1 stays finite",
          "[engine][idle][multirack][e1c4][t4.3a]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(EngineConfig {});

    voicetest::TestBuffer dc(std::vector<float>(512, 0.1f));
    for (int r = 0; r < base::kScenes; ++r)
    {
        dsp::retain(dc.get());
        e->setSample(r, 0, dc.get());
        engine::mix::StripParams sp;
        sp.volume = 100;
        e->mixer().setStrip(r, 0, sp, 0);
        e->mixer().setTrackRackBus(r, 0, r);
    }
    e->mixer().prepare(voicetest::kRate, engine::kBlockFrames);

    std::array<float, engine::kBlockFrames> inL {}, inR {}, outL {}, outR {};
    auto runOne = [&]() {
        std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
        std::array<float*, Engine::kOutputs> outPtrs {};
        outPtrs[0] = outL.data();
        outPtrs[1] = outR.data();
        AudioIO io;
        io.in = inPtrs.data();
        io.numIn = 2;
        io.out = outPtrs.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 8; ++blk)
        runOne();
    REQUIRE(e->sleepingRacksMask() == 0xFFFFu);
    REQUIRE(e->buffers().activeScenesMask == 0u);

#if APP_RT_CHECKS
    const std::size_t violationsBefore = base::rt::violationCount();
#endif

    for (int r = 0; r < base::kScenes; ++r)
    {
        engine::mix::StripParams sp;
        sp.volume = 100;
        sp.mute = false;
        e->mixer().setStrip(r, 0, sp, 0);
        engine::mix::RackBusParams rp;
        rp.volume = 100;
        rp.mute = false;
        e->mixer().setRackBus(r, r, rp, 0);
    }
    for (int r = 0; r < base::kScenes; ++r)
    {
        engine::notes::NoteEvent ev {};
        ev.rack = static_cast<std::uint8_t>(r);
        ev.track = 0;
        ev.velocity = 127;
        ev.kind = engine::notes::NoteKind::On;
        ev.source = engine::notes::NoteSource::Pad;
        ev.frame = static_cast<std::uint8_t>((r * 4) % engine::kBlockFrames);
        REQUIRE(e->router().push(ev));
    }

    float peak = 0.0f;
    for (int blk = 0; blk < 8; ++blk)
    {
        runOne();
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            REQUIRE(std::isfinite(outL[static_cast<std::size_t>(i)]));
            REQUIRE(std::isfinite(outR[static_cast<std::size_t>(i)]));
            peak = std::max(peak, std::fabs(outL[static_cast<std::size_t>(i)]));
            peak = std::max(peak, std::fabs(outR[static_cast<std::size_t>(i)]));
        }
    }
    CHECK(e->sleepingRacksMask() != 0xFFFFu);
    CHECK(e->buffers().activeScenesMask != 0u);
    CHECK(peak > 0.01f);
    CHECK(peak < 4.0f);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif

    for (int r = 0; r < base::kScenes; ++r)
        e->setSample(r, 0, nullptr);
}

TEST_CASE("E1C4.T4.3B: cross-rack steal storm under softVoiceCap=32 keeps bus isolation and logs flight events",
          "[engine][multirack][steal][e1c4][t4.3b]")
{
    auto e = std::make_unique<Engine>();
    EngineConfig cfg;
    cfg.measureBlockCycles = false;
    e->prepare(cfg);

    auto govCfg = e->dspGovernor().config();
    govCfg.attackAlpha = 1.0f;
    govCfg.releaseAlpha = 1.0f;
    e->dspGovernor().setConfig(govCfg);

    voicetest::TestBuffer dc(std::vector<float>(512, 0.1f));
    for (int r = 0; r < 8; ++r)
    {
        for (int t = 0; t < 8; ++t)
        {
            dsp::retain(dc.get());
            e->setSample(r, t, dc.get());
            engine::mix::StripParams sp;
            sp.volume = 90;
            e->mixer().setStrip(r, t, sp, 0);
            e->mixer().setTrackRackBus(r, t, r);
        }
        engine::mix::RackBusParams rp;
        rp.volume = 95;
        e->mixer().setRackBus(r, r, rp, 0);
    }
    e->mixer().prepare(voicetest::kRate, engine::kBlockFrames);

    e->setMeasureBlockCycles(true, 1.0e9);
    for (int b = 0; b < 2; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    REQUIRE(e->dspGovernor().dspHigh());
    REQUIRE(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);

#if APP_RT_CHECKS
    const std::size_t violationsBefore = base::rt::violationCount();
#endif

    // Phase 1: fill to soft cap (32 voices on racks 0-3) and render so victims are truly active
    // (TrackVoice::active() only after render, so steal tails require prior blocks).
    int pushed1 = 0;
    for (int r = 0; r < 4; ++r)
    {
        for (int t = 0; t < 8; ++t)
        {
            engine::notes::NoteEvent ev {};
            ev.rack = static_cast<std::uint8_t>(r);
            ev.track = static_cast<std::uint8_t>(t);
            ev.velocity = 110;
            ev.kind = engine::notes::NoteKind::On;
            ev.source = engine::notes::NoteSource::Sequencer;
            ev.frame = static_cast<std::uint8_t>((r * 8 + t) % engine::kBlockFrames);
            if (e->router().push(ev))
                ++pushed1;
        }
    }
    REQUIRE(pushed1 == 32);
    for (int b = 0; b < 2; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }
    REQUIRE(e->voicePool().activeCount() == 32);

    // Phase 2: cross-track steal storm on distinct racks/tracks (racks 4-7) over softVoiceCap=32.
    // preActiveVoices(32) + newTrackStarts(32) > cap(32) and active victims -> CrossTrackSteal.
    int pushed = 0;
    for (int r = 4; r < 8; ++r)
    {
        for (int t = 0; t < 8; ++t)
        {
            engine::notes::NoteEvent ev {};
            ev.rack = static_cast<std::uint8_t>(r);
            ev.track = static_cast<std::uint8_t>(t);
            ev.velocity = 110;
            ev.kind = engine::notes::NoteKind::On;
            ev.source = engine::notes::NoteSource::Sequencer;
            ev.frame = static_cast<std::uint8_t>(((r - 4) * 8 + t) % engine::kBlockFrames);
            if (e->router().push(ev))
                ++pushed;
        }
    }
    REQUIRE(pushed == 32);

    float peak = 0.0f;
    float maxStep = 0.0f;
    float prevL = 0.0f;
    for (int blk = 0; blk < 6; ++blk)
    {
        {
            base::rt::ScopedRealtimeThread rt;
            e->processBlock();
        }
        const auto& b = e->buffers();
        float blockPeak = 0.0f;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            const float l = b.master.l[static_cast<std::size_t>(i)];
            const float r = b.master.r[static_cast<std::size_t>(i)];
            REQUIRE(std::isfinite(l));
            REQUIRE(std::isfinite(r));
            blockPeak = std::max(blockPeak, std::fabs(l));
            blockPeak = std::max(blockPeak, std::fabs(r));
            if (blk > 0 || i > 0)
                maxStep = std::max(maxStep, std::fabs(l - prevL));
            prevL = l;
        }
        peak = std::max(peak, blockPeak);
    }
    CHECK(peak > 0.01f);
    CHECK(peak < 4.0f);
    CHECK(maxStep < 0.6f);
    CHECK(e->voicePool().softVoiceCap() == base::kSoftVoiceCap);
    CHECK(e->voicePool().activeCount() <= base::kGlobalVoices);

    for (int r = 8; r < base::kScenes; ++r)
    {
        CHECK(e->buffers().activeTracksMask[static_cast<std::size_t>(r)] == 0u);
        float busPeak = 0.0f;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            busPeak = std::max(busPeak, std::fabs(e->buffers().rackBus[static_cast<std::size_t>(r)].l[i]));
            busPeak = std::max(busPeak, std::fabs(e->buffers().rackBus[static_cast<std::size_t>(r)].r[i]));
        }
        CHECK(busPeak == 0.0f);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif

    std::array<engine::RtFlightEvent, engine::RtFlightRecorder::kCapacity> snap {};
    const std::size_t count = e->snapshotFlightRecorder(std::span<engine::RtFlightEvent>(snap));
    bool sawSteal = false;
    bool sawCapDrop = false;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (snap[i].kind == engine::RtFlightEventKind::CrossTrackSteal)
            sawSteal = true;
        if (snap[i].kind == engine::RtFlightEventKind::SoftVoiceCapDrop)
            sawCapDrop = true;
    }
    CHECK(sawSteal);
    CHECK(sawCapDrop);

    for (int r = 0; r < 8; ++r)
    {
        for (int t = 0; t < 8; ++t)
            e->setSample(r, t, nullptr);
    }
}
