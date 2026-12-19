// PR-R4 Pass 2 (Forensic QA): cross-TU RT/Cold linkage & functional parity of the split engine "god-files".
//
// The refactor moved cold setters (MixerCold.cpp, FxSlotBankParams/Lifecycle.cpp, GlobalVoicePoolCold.cpp,
// EngineSetup.cpp) into translation units distinct from the real-time stages (MixerProcess/Rack.cpp,
// FxSlotBank stage API, GlobalVoicePoolSteal.cpp, EngineTracks.cpp). Every test here links BOTH halves through the
// public headers, runs the cold setup first, then drives the RT path, and asserts compiled runtime state (finite
// audio, gain/mute/meter behaviour, voice counts, feed publication). No static-string/file-reading tests.

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"

#include "engine/Engine.h"
#include "engine/mix/Mixer.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/scene/SceneImage.h"

#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"

#include "model/InputCodes.h"
#include "model/Project.h"

#include "unit/engine/FxBankTestUtil.h"
#include "unit/engine/MixerTestUtil.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr double kRate = 44100.0;

bool finiteSpan(const float* p, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        if (! std::isfinite(p[i]))
            return false;
    return true;
}

float peakSpan(const float* p, int n) noexcept
{
    float peak = 0.0f;
    for (int i = 0; i < n; ++i)
        peak = std::max(peak, std::fabs(p[i]));
    return peak;
}

using engine::fxbank::FxSlotBank;
using engine::mix::GlobalParam;
using engine::mix::StripParams;

StripParams plainStrip(int volume, int pan, int send, bool mute) noexcept
{
    StripParams s;
    s.volume = static_cast<std::uint8_t>(volume);
    s.pan = static_cast<std::int8_t>(pan);
    s.send = static_cast<std::uint8_t>(send);
    s.mute = mute;
    return s;
}
} // namespace

// -----------------------------------------------------------------------------------------------------------
// 1. Mixer: cold setup (MixerCold.cpp) -> split RT chain (beginTracks/stripTrack/endTracks/processRacks/
//    processSend/processMaster in MixerProcess.cpp + MixerRack.cpp). Finite output + gain/mute/meter parity.
// -----------------------------------------------------------------------------------------------------------
TEST_CASE("pr_r4.mixer: cold setters link across TUs and drive the split RT chain with gain/mute/meter parity",
          "[pr_r4][engine][mix]")
{
    mixertest::Rig rig;
    rig.m().prepare(kRate, kN);

    // ---- cold setters ----
    rig.m().setGlobal(GlobalParam::MasterVolume, 100, 0);
    rig.m().setGlobal(GlobalParam::SendReturnVolume, 100, 0);
    rig.m().setGlobal(GlobalParam::SendBReturnVolume, 100, 0);

    engine::mix::RackBusParams rack;
    rack.volume = 100;
    rack.pan = 0;
    rack.send = 0;
    rig.m().setRackBus(0, 0, rack, 0);
    CHECK(rig.m().rackBus(0, 0).volume == 100);

    rig.m().setScene(0, 0);
    for (int tr = 0; tr < base::kTracks; ++tr)
        rig.m().setStrip(0, tr, plainStrip(100, 0, 0, false), 0);
    rig.m().setScene(1, 0);
    for (int tr = 0; tr < base::kTracks; ++tr)
        rig.m().setStrip(1, tr, plainStrip(0, 0, 0, true), 0); // scene 1: muted / zero gain
    rig.m().setScene(0, 0);

    CHECK(rig.m().strip(0, 0).volume == 100);
    CHECK_FALSE(rig.m().strip(0, 0).mute);
    CHECK(rig.m().strip(1, 0).mute);
    CHECK(rig.m().global(GlobalParam::MasterVolume) == 100);

    // Runs the four RT stages explicitly, exactly as Mixer::process() would, and returns the master peak.
    const auto runSplit = [&](std::uint32_t active, float value) {
        rig.b->activeTracks = active;
        for (int tr = 0; tr < base::kTracks; ++tr)
            for (int f = 0; f < kN; ++f)
            {
                rig.b->track[static_cast<std::size_t>(tr)].l[static_cast<std::size_t>(f)] = value;
                rig.b->track[static_cast<std::size_t>(tr)].r[static_cast<std::size_t>(f)] = value;
            }
        base::rt::ScopedRealtimeThread rt;
        rig.m().beginTracks(*rig.b);
        for (int tr = 0; tr < base::kTracks; ++tr)
            rig.m().stripTrack(tr, *rig.b, rig.hooks, ((active >> tr) & 1u) != 0u);
        rig.m().endTracks(*rig.b);
        rig.m().processRacks(*rig.b, rig.hooks);
        rig.m().processSend(*rig.b, rig.hooks);
        rig.m().processMaster(*rig.b, rig.hooks);
        return peakSpan(rig.b->master.l, kN);
    };

    // A single present track at unity reaches the master; several blocks settle the cold ramps.
    float peakOn = 0.0f;
    for (int block = 0; block < 4; ++block)
        peakOn = runSplit(1u << 0, 0.5f);
    CHECK(std::isfinite(peakOn));
    CHECK(peakOn > 0.1f);
    CHECK(finiteSpan(rig.b->master.r, kN));
    CHECK(std::isfinite(rig.m().meters().peak[engine::mix::kMeterMaster][0]));
    CHECK(std::isfinite(rig.m().meters().peak[engine::mix::kMeterMaster][1]));

    // Gain 0 mutes the strip across the TU boundary.
    rig.m().setStrip(0, 0, plainStrip(0, 0, 0, false), 0);
    float peakZeroGain = 0.0f;
    for (int block = 0; block < 4; ++block)
        peakZeroGain = runSplit(1u << 0, 0.5f);
    CHECK(peakZeroGain < 1e-6f);

    // Mute gate silences the strip even at unity fader.
    rig.m().setStrip(0, 0, plainStrip(100, 0, 0, true), 0);
    float peakMuted = 0.0f;
    for (int block = 0; block < 4; ++block)
        peakMuted = runSplit(1u << 0, 0.5f);
    CHECK(peakMuted < 1e-6f);

    // setScene() (cold focus update) selects scene 1's muted strips -> silence; back to scene 0 -> audio.
    rig.m().setStrip(0, 0, plainStrip(100, 0, 0, false), 0);
    rig.m().setScene(1, 0);
    float peakScene1 = 0.0f;
    for (int block = 0; block < 4; ++block)
        peakScene1 = runSplit(1u << 0, 0.5f);
    CHECK(peakScene1 < 1e-6f);
    rig.m().setScene(0, 0);
    float peakScene0 = 0.0f;
    for (int block = 0; block < 4; ++block)
        peakScene0 = runSplit(1u << 0, 0.5f);
    CHECK(peakScene0 > 0.1f);

    // Send tap: a non-zero send marks the send bus used, with a finite send return.
    rig.m().setStrip(0, 0, plainStrip(100, 0, 100, false), 0);
    (void)runSplit(1u << 0, 0.5f);
    CHECK(rig.m().sendBusUsed());
    CHECK(finiteSpan(rig.m().sendReturn().l, kN));

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

// -----------------------------------------------------------------------------------------------------------
// 2. FxSlotBank: cold chain/param/lifecycle setters (FxSlotBankParams/Lifecycle.cpp) -> RT stage chains
//    (processTrackChain/processSendChain/processMasterChain). Finite output + gain/bypass + tail claim.
// -----------------------------------------------------------------------------------------------------------
TEST_CASE("pr_r4.fxslotbank: cold chain/param setters drive the split RT stage chains with gain/bypass parity",
          "[pr_r4][engine][fx]")
{
    FxSlotBank bank;
    bank.build(fx::EffectRegistry::builtin(), banktest::kTestFlags);
    REQUIRE(bank.prepare(kRate, kN));
    bank.setFocusedRack(0);

    const auto insertTypes = bank.types(fx::SlotKind::Insert);
    const int gainIdx = fx::typeIndexOf(insertTypes, "gainTest");
    REQUIRE(gainIdx >= 0);

    // ---- cold setters on an allocated 2D track chain ----
    bool okType = false, okKnob = false, okBypass = false;
    {
        base::rt::ScopedRealtimeThread rt;
        okType = bank.setTrackType(0, 3, 0, gainIdx);
        okKnob = bank.setTrackKnob(0, 3, 0, gainIdx, 0, 100.0f / 127.0f); // index 100 = unity
        okBypass = bank.setTrackBypass(0, 3, 0, false);
    }
    CHECK(okType);
    CHECK(okKnob);
    CHECK(okBypass);
    CHECK(bank.trackChainFor(0, 3) >= 0);
    CHECK(bank.storedTrack(0, 3, 0, gainIdx, 0) == Catch::Approx(100.0f / 127.0f).margin(1e-6f));

    std::array<float, kN> l {}, r {};
    const auto runTrack = [&]() {
        float out = 0.0f;
        for (int block = 0; block < 6; ++block)
        {
            base::rt::ScopedRealtimeThread rt;
            bank.beginBlock(banktest::context(), false);
            l.fill(1.0f);
            r.fill(1.0f);
            bank.processTrackChain(0, 3, l.data(), r.data());
            out = l[0];
        }
        return out;
    };

    // Unity gain: the chain passes the signal through and stays finite on both channels.
    const float unityOut = runTrack();
    CHECK(std::isfinite(unityOut));
    CHECK(unityOut == Catch::Approx(1.0f).margin(1e-5f));
    CHECK(finiteSpan(r.data(), kN));

    // Gain index 0 = silence after settling; bypass = dry pass-through.
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.setTrackKnob(0, 3, 0, gainIdx, 0, 0.0f));
    }
    const float silentOut = runTrack();
    CHECK(std::fabs(silentOut) < 1e-4f);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.setTrackBypass(0, 3, 0, true));
    }
    const float bypassOut = runTrack();
    CHECK(bypassOut == Catch::Approx(1.0f).margin(1e-5f));

    // Send and master stage chains: cold typed slots, RT processing, finite output. Type indices are per kind.
    const int sendGainIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Send), "gainTest");
    const int masterGainIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Master), "gainTest");
    REQUIRE(sendGainIdx >= 0);
    REQUIRE(masterGainIdx >= 0);
    {
        base::rt::ScopedRealtimeThread rt;
        bank.setType(engine::fxbank::kSendSlot, sendGainIdx);
        bank.setKnob(engine::fxbank::kSendSlot, sendGainIdx, 0, 100.0f / 127.0f);
        bank.setType(engine::fxbank::kMasterSlot, masterGainIdx);
        bank.setKnob(engine::fxbank::kMasterSlot, masterGainIdx, 0, 100.0f / 127.0f);
    }
    bool sendRan = false;
    float sendOut = 0.0f, masterOut = 0.0f;
    for (int block = 0; block < 8; ++block)
    {
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(banktest::context(), false);
        l.fill(1.0f);
        r.fill(1.0f);
        sendRan = bank.processSendChain(l.data(), r.data());
        sendOut = l[0];
        l.fill(1.0f);
        r.fill(1.0f);
        bank.processMasterChain(l.data(), r.data());
        masterOut = l[0];
    }
    CHECK(sendRan);
    CHECK(std::isfinite(sendOut));
    CHECK(sendOut == Catch::Approx(1.0f).margin(1e-5f));
    CHECK(masterOut == Catch::Approx(1.0f).margin(1e-5f));
    CHECK(finiteSpan(r.data(), kN));

    // claimTailTracks: a configured insert keeps a silent track's tail alive (RT stage -> bank seam).
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.setTrackType(0, 9, 0, gainIdx));
        bank.beginBlock(banktest::context(), false);
    }
    auto b = std::make_unique<engine::BlockBuffers>();
    b->activeTracks = 0;
    std::uint32_t claimed = 0;
    {
        base::rt::ScopedRealtimeThread rt;
        claimed = bank.claimTailTracks(*b);
    }
    CHECK((claimed & (1u << 9)) != 0u); // the newly configured silent track's tail is claimed
    CHECK((claimed & (1u << 3)) != 0u); // so is the earlier gain/bypass insert

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

TEST_CASE("pr_r4.fxslotbank: OnDemand hot-swap retirement feeds takeReleased/takeReleasedWithDescriptor",
          "[pr_r4][engine][fx][pool]")
{
    FxSlotBank bank;
    bank.build(fx::EffectRegistry::builtin(), banktest::kTestFlags, fx::Instances::OnDemand);
    REQUIRE(bank.prepare(kRate, kN));

    const auto types = bank.types(fx::SlotKind::Insert);
    const int tA = fx::typeIndexOf(types, "gainTest");
    int tB = -1;
    for (int idx = 0; idx < static_cast<int>(types.size()); ++idx)
        if (idx != tA && types[static_cast<std::size_t>(idx)] != nullptr)
        {
            tB = idx;
            break;
        }
    REQUIRE(tA >= 0);
    REQUIRE(tB >= 0);

    constexpr int phys = 0;
    auto first = bank.acquireInstancePhysical(phys, tA);
    REQUIRE(first != nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.adoptPhysical(phys, tA, first.release()) == nullptr);
    }

    auto second = bank.acquireInstancePhysical(phys, tB);
    REQUIRE(second != nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.adoptPhysical(phys, tB, second.release()) == nullptr);
    }
    CHECK(bank.physicalSlot(phys).hasReleased());

    fx::FxProcessor::ReleasedInstance released {};
    {
        base::rt::ScopedRealtimeThread rt;
        released = bank.takeReleasedWithDescriptor();
    }
    REQUIRE(released.instance != nullptr);
    CHECK(released.descriptor != nullptr);
    CHECK(released.descriptor->id == "gainTest");
    delete released.instance;
    released.instance = nullptr;

    auto third = bank.acquireInstancePhysical(phys, tA);
    REQUIRE(third != nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.adoptPhysical(phys, tA, third.release()) == nullptr);
    }
    fx::EffectBase* raw = nullptr;
    {
        base::rt::ScopedRealtimeThread rt;
        raw = bank.takeReleased();
    }
    REQUIRE(raw != nullptr);
    delete raw;

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

// -----------------------------------------------------------------------------------------------------------
// 3. GlobalVoicePool: cold setup (GlobalVoicePoolCold.cpp) -> split RT trigger/render/steal/release
//    (GlobalVoicePool.cpp + GlobalVoicePoolSteal.cpp). Finite audio + zero stuck voices.
// -----------------------------------------------------------------------------------------------------------
TEST_CASE("pr_r4.voicepool: cold setters link across TUs and drive split RT trigger/render/steal/release",
          "[pr_r4][engine][voice]")
{
    auto pool = std::make_unique<engine::voice::GlobalVoicePool>();
    pool->prepare(kRate, kN);

    // ---- cold setters ----
    CHECK(pool->setSampleRate(kRate));
    CHECK(pool->sampleRate() == Catch::Approx(kRate));
    pool->setTempo(120.0);
    engine::mod::AmpEnvParams env {};
    env.attack = 0;
    env.hold = 0;
    env.release = 0;
    pool->setEnvParams(0, 0, env, 120.0);
    CHECK(pool->envParams(0, 0).attack == env.attack);
    pool->setSoftVoiceCap(base::kGlobalVoices);
    CHECK(pool->softVoiceCap() == base::kGlobalVoices);

    voicetest::TestBuffer buf(voicetest::sine(8192, 220.0, kRate, 0.5f),
                              voicetest::sine(8192, 330.0, kRate, 0.5f));
    const auto params = voicetest::playback(0, engine::voice::kWholeSample, true);
    std::array<float, kN> dstL {}, dstR {};

    // Trigger 48 voices across racks 0..3; render every active (rack, track) to finite audio.
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < base::kGlobalVoices; ++i)
        {
            const int rack = i % 4;
            const int track = i % base::kTracks;
            const int slot = pool->trigger(rack, track, 0, buf.get(), params, 0.0f, 0, 1.0f, 0.5f);
            REQUIRE(slot >= 0);
            REQUIRE(slot < base::kGlobalVoices);
        }
        CHECK(pool->activeCount() == base::kGlobalVoices);
        for (int rack = 0; rack < 4; ++rack)
            for (int track = 0; track < base::kTracks; ++track)
            {
                dstL.fill(0.0f);
                dstR.fill(0.0f);
                if (pool->renderTrack(rack, track, dstL.data(), dstR.data()))
                {
                    CHECK(finiteSpan(dstL.data(), kN));
                    CHECK(finiteSpan(dstR.data(), kN));
                }
            }
    }
    for (int rack = 0; rack < 4; ++rack)
        CHECK(pool->voicesForRack(rack) > 0);
    CHECK(pool->voicesForRack(5) == 0);

    // Steal: one more trigger at the hard ceiling reuses a slot; the count stays capped.
    int extraSlot = -1;
    {
        base::rt::ScopedRealtimeThread rt;
        extraSlot = pool->trigger(5, 7, 0, buf.get(), params, 0.0f, 0, 1.0f, 0.7f);
    }
    REQUIRE(extraSlot >= 0);
    CHECK(pool->activeCount() <= base::kGlobalVoices);

    // Soft cap setter links across TUs and reads back.
    pool->setSoftVoiceCap(base::kSoftVoiceCap);
    CHECK(pool->softVoiceCap() == base::kSoftVoiceCap);

    // Release: hard stop leaves no stuck voices at all.
    {
        base::rt::ScopedRealtimeThread rt;
        pool->hardStop();
    }
    CHECK(pool->activeCount() == 0);
    CHECK(pool->activeScenesMask() == 0);
    for (int slot = 0; slot < base::kGlobalVoices; ++slot)
        CHECK_FALSE(pool->slotMeta(slot).occupied);

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}

// -----------------------------------------------------------------------------------------------------------
// 4. Engine: cold scene/link setup (EngineSetup.cpp: prepare/installScene/activateScene/setFocusedRack) ->
//    RT processBlock (Engine.cpp/EngineTracks.cpp). Finite stereo MAIN output + UI feed publication.
// -----------------------------------------------------------------------------------------------------------
TEST_CASE("pr_r4.engine: cold scene/focus setters and RT processBlock publish finite stereo output and feed",
          "[pr_r4][engine][engine]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});

    // ---- cold setup ----
    model::Project project {};
    const auto image = engine::scene::buildSceneImage(project, 0, e->fx());
    REQUIRE(image != nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*image);
        e->activateScene(0);
        e->setFocusedRack(1);
    }
    CHECK(e->currentScene() == 0);
    CHECK(e->focusedRack() == 1);

    // Patch a THRU track so RT blocks carry real signal, then drive processBlock() directly.
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type,
                              static_cast<float>(model::TrackType::Thru));
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Input,
                              static_cast<float>(model::input::kCodeLine));

    const std::uint64_t blocksBefore = e->blocks();
    {
        base::rt::ScopedRealtimeThread rt;
        for (int block = 0; block < 8; ++block)
            e->processBlock();
    }
    CHECK(e->blocks() >= blocksBefore + 8);
    CHECK(finiteSpan(e->buffers().master.l, kN));
    CHECK(finiteSpan(e->buffers().master.r, kN));

    // Drive the period adapter (which calls processBlock internally and publishes the feed) with stereo input.
    std::array<float, kN> inL {}, inR {};
    for (int f = 0; f < kN; ++f)
        inL[static_cast<std::size_t>(f)] = inR[static_cast<std::size_t>(f)] =
            0.25f * std::sin(0.05f * static_cast<float>(f));
    std::array<const float*, 2> in {inL.data(), inR.data()};

    std::vector<std::vector<float>> bufs(static_cast<std::size_t>(engine::Engine::kOutputs),
                                         std::vector<float>(static_cast<std::size_t>(kN), 0.0f));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();

    for (int period = 0; period < 32; ++period)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = kN;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    }

    CHECK(finiteSpan(bufs[0].data(), kN)); // MAIN L
    CHECK(finiteSpan(bufs[1].data(), kN)); // MAIN R
    CHECK(peakSpan(bufs[0].data(), kN) > 0.0f);

    const auto feed = e->uiFeed();
    CHECK(feed.blocks == e->blocks());
    CHECK(feed.focusedRack == 1);
    CHECK(feed.scene == 0);
    CHECK(std::isfinite(feed.peak[engine::mix::kMeterMaster][0]));
    CHECK(std::isfinite(feed.peak[engine::mix::kMeterMaster][1]));

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0u);
#endif
}
