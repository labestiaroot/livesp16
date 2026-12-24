// PR-B7A Pass 2 forensic parity suite (16x16 full platform parity P0/P1):
//   - P0-1: Concurrent background-rack LFO modulation (LfoStage + ModMatrix + TrackModSink + SourceBank)
//           modulates pitch, env A/H/D/S/R, track FX, and rack bus V/P/SA/SB on Rack 5 Track 3 while focusedRack = 0
//           and leaves Rack 0 Track 3 and Rack 0 bus 100% untouched.
//   - P0-2: Per-rack FxSlotBank masks (duckMask, triggerOffset, midiTrackMask, rackTriggerFlash_),
//           Ducker exclusive external SC triggering vs nullptr legacy triggerMask, and Ducker across
//           Track Insert, Rack Bus, Send A, Send B, and Master.
//   - P0-3: SidechainGraph srcEp.rack != dstEp.rack symmetry, independent sorted trackWaves[0..15] in block N,
//           and BOMB #1 BusKind::Track muted-rack ghost key (PreFader & PostInsert live vs PostFader silence).
//   - P1-2: MidiStage / MidiOutGen independent per-rack lastScene_[16] Bank/Program emission.
#include "../midi/MidiRig.h"
#include "unit/engine/FxBankTestUtil.h"
#include "unit/engine/NoteRig.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockBuffers.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/Mixer.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Compressor.h"
#include "fx/effects/Ducker.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

using engine::Engine;
using engine::fxbank::FxMeterFeed;
using engine::fxbank::FxSlotBank;
using engine::fxbank::insertSlot;
using engine::fxbank::kFxSlots;
using engine::fxbank::kSparseFxSlots;
using engine::fxbank::masterSlot;
using engine::fxbank::RackBlockMasks;
using engine::fxbank::rackSlot;
using engine::fxbank::sendASlot;
using engine::fxbank::sendBSlot;
using engine::fxbank::SidechainGraph;
using engine::fxbank::sparseInsertSlot;
using engine::fxbank::sparseMasterSlot;
using engine::fxbank::sparseRackSlot;
using engine::fxbank::sparseSendASlot;
using engine::fxbank::sparseSendBSlot;
using engine::mod::LfoParams;
using engine::mod::LfoShape;
using engine::mod::LfoTargetKind;
using engine::mod::TrackModSink;
using fx::effects::Ducker;
using params::ParamId;

namespace
{
using FxMap = std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>;

constexpr int kN = engine::kBlockFrames;

FxMap emptyFxMap() noexcept
{
    FxMap m{};
    for (auto& row : m)
        row.fill(-1);
    return m;
}

int findTypeIndex(const FxSlotBank& bank, ::fx::SlotKind kind, std::string_view id) noexcept
{
    const auto list = bank.types(kind);
    for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i] != nullptr && list[i]->id == id)
            return static_cast<int>(i);
    return -1;
}

int waveOfTrack(const SidechainGraph& g, int rack, int track) noexcept
{
    const int count = g.trackWaveCount(rack);
    const std::uint16_t bit = static_cast<std::uint16_t>(1u << track);
    for (int w = 0; w < count; ++w)
        if ((g.trackWave(rack, w) & bit) != 0u)
            return w;
    return -1;
}

void configureDuckerParams(FxSlotBank& fx, int rack, int track, int unit, int duckerType, int sourceTrack) noexcept
{
    REQUIRE(fx.setTrackType(rack, track, unit, duckerType));
    REQUIRE(fx.setTrackOption(rack, track, unit, duckerType, Ducker::kOptSync, 0));
    REQUIRE(fx.setTrackOption(rack, track, unit, duckerType, Ducker::kOptSource, sourceTrack));
    REQUIRE(fx.setTrackOption(rack, track, unit, duckerType, Ducker::kOptFollowMidi, 0));
    REQUIRE(fx.setTrackKnob(rack, track, unit, duckerType, 0, 0.0f));            // 1-sample attack
    REQUIRE(fx.setTrackKnob(rack, track, unit, duckerType, 1, 0.5f));            // linear attack curve
    REQUIRE(fx.setTrackKnob(rack, track, unit, duckerType, 2, 9.0f / 79999.0f)); // ~1 ms release
    REQUIRE(fx.setTrackKnob(rack, track, unit, duckerType, 3, 0.5f));            // linear release curve
    REQUIRE(fx.setTrackKnob(rack, track, unit, duckerType, 5, 1.0f));            // 100% depth
}

void configureDuckerSlot(FxSlotBank& fx, int logicalSlot, int duckerType, int sourceTrack) noexcept
{
    fx.setType(logicalSlot, duckerType);
    fx.setOption(logicalSlot, duckerType, Ducker::kOptSync, 0);
    fx.setOption(logicalSlot, duckerType, Ducker::kOptSource, sourceTrack);
    fx.setOption(logicalSlot, duckerType, Ducker::kOptFollowMidi, 0);
    fx.setKnob(logicalSlot, duckerType, 0, 0.0f);
    fx.setKnob(logicalSlot, duckerType, 1, 0.5f);
    fx.setKnob(logicalSlot, duckerType, 2, 9.0f / 79999.0f);
    fx.setKnob(logicalSlot, duckerType, 3, 0.5f);
    fx.setKnob(logicalSlot, duckerType, 5, 1.0f);
}

void configureDuckerUnit(Ducker& d, int sourceTrack = 0, float depth = 1.0f) noexcept
{
    d.prepare(44100.0, kN);
    d.setOption(Ducker::kOptSync, 0);
    d.setOption(Ducker::kOptSource, sourceTrack);
    d.setOption(Ducker::kOptFollowMidi, 0);
    d.setParam(0, 0.0f);   // 1-sample attack
    d.setParam(1, 0.5f);   // linear attack curve
    d.setParam(2, 0.005f); // ~40 ms release (stays active past block end)
    d.setParam(3, 0.5f);   // linear release curve
    d.setParam(5, depth);
    d.reset();
}

void runEngineBlocks(Engine& eng, int blocks)
{
    std::vector<float> inL(kN, 0.0f);
    std::vector<float> inR(kN, 0.0f);
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(kN, 0.0f));
    std::array<float*, Engine::kOutputs> out{};
    for (int ch = 0; ch < Engine::kOutputs; ++ch)
        out[static_cast<std::size_t>(ch)] = bufs[static_cast<std::size_t>(ch)].data();
    std::array<const float*, 2> in{inL.data(), inR.data()};
    for (int blk = 0; blk < blocks; ++blk)
    {
        engine::AudioIO io{};
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = kN;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

void runProcessBlock(Engine& eng, int blocks)
{
    for (int blk = 0; blk < blocks; ++blk)
    {
        base::rt::ScopedRealtimeThread rt;
        eng.processBlock();
    }
}

LfoParams makeMultiLfo(const std::array<ParamId, model::kLfoTargets>& dests) noexcept
{
    LfoParams p{};
    p.shape = LfoShape::SawDown; // starts at +1.0f at phase 0 so modulation is unmistakable immediately
    p.speed = 40.0f;
    p.depth = 100;
    p.phase = 0;
    p.mode = model::LfoTriggerMode::Free;
    p.triggerOn = model::LfoTriggerOn::Pad;
    p.sync = false;
    p.bypass = false;
    p.destination = engine::mod::kNoDest;
    for (std::size_t i = 0; i < dests.size(); ++i)
    {
        p.targets[i].dest = dests[i];
        p.targets[i].depth = 80;
        p.targets[i].kind = LfoTargetKind::Catalogue;
    }
    return p;
}

engine::mod::AmpEnvParams makeMidEnv() noexcept
{
    engine::mod::AmpEnvParams env{};
    env.bypass = false;
    env.attack = 40;
    env.hold = 60;
    env.decay = 40;
    env.sustain = 64;
    env.release = 40;
    return env;
}

bool hasChannelMessage(const std::vector<miditest::Sent>& msgs, std::uint8_t chZeroBased, std::uint8_t d0,
                       int d1 = -1) noexcept
{
    for (const auto& m : msgs)
    {
        if (m.bytes.empty() || (m.bytes[0] & 0x0Fu) != chZeroBased)
            continue;
        if (m.bytes.size() >= 2 && m.bytes[1] == d0 && (d1 < 0 || (m.bytes.size() >= 3 && m.bytes[2] == d1)))
            return true;
    }
    return false;
}

int countProgramChangesForChannel(const std::vector<miditest::Sent>& msgs, std::uint8_t chZeroBased) noexcept
{
    int count = 0;
    for (const auto& m : msgs)
    {
        if (m.bytes.size() >= 2 && (m.bytes[0] & 0xF0u) == 0xC0u && (m.bytes[0] & 0x0Fu) == chZeroBased)
            ++count;
    }
    return count;
}

bool allFinite(const std::array<float, kN>& buf) noexcept
{
    for (const float v : buf)
        if (! std::isfinite(v))
            return false;
    return true;
}

float minSample(const std::array<float, kN>& buf) noexcept
{
    float mn = buf[0];
    for (const float v : buf)
        mn = std::min(mn, v);
    return mn;
}
} // namespace

TEST_CASE("b7a.p0_1.lfo_background_rack_isolation: Rack 5 Track 3 modulates without touching focused Rack 0",
          "[b7a][engine][lfo][parity]")
{
    auto eng = std::make_unique<Engine>();
    eng->prepare(engine::EngineConfig{});
    eng->setFocusedRack(0);
    eng->lfos().setConcurrentRacks(true);
    REQUIRE(eng->lfos().concurrentRacks());

    // Allocate track FX on both Rack 0 Track 3 and Rack 5 Track 3 using the same effect type.
    const int filterType = findTypeIndex(eng->fx(), ::fx::SlotKind::Insert, "filter");
    REQUIRE(filterType >= 0);
    REQUIRE(eng->fx().allocateTrackChain(0, 3) >= 0);
    REQUIRE(eng->fx().allocateTrackChain(5, 3) >= 0);
    REQUIRE(eng->fx().setTrackType(0, 3, 0, filterType));
    REQUIRE(eng->fx().setTrackType(5, 3, 0, filterType));
    REQUIRE(eng->fx().setTrackKnob(0, 3, 0, filterType, 0, 0.5f)); // cutoff
    REQUIRE(eng->fx().setTrackKnob(5, 3, 0, filterType, 0, 0.5f));
    REQUIRE(eng->fx().setTrackKnob(0, 3, 0, filterType, 5, 1.0f)); // 100% wet
    REQUIRE(eng->fx().setTrackKnob(5, 3, 0, filterType, 5, 1.0f));
    // Settle FxShell activation crossfade (147 frames) before comparing Rack 0 vs Rack 5 filter output.
    {
        alignas(16) std::array<float, kN> wl{}, wr{};
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 4; ++b)
        {
            wl.fill(0.0f);
            wr.fill(0.0f);
            eng->fx().processTrackChain(0, 3, wl.data(), wr.data());
            wl.fill(0.0f);
            wr.fill(0.0f);
            eng->fx().processTrackChain(5, 3, wl.data(), wr.data());
        }
    }

    // Configure matching strip and rack bus baselines on Rack 0 and Rack 5.
    engine::mix::StripParams baseStrip{};
    baseStrip.volume = 80;
    baseStrip.pan = 0;
    baseStrip.send = 40;
    baseStrip.sendB = 40;
    eng->mixer().setStrip(0, 3, baseStrip, 0);
    eng->mixer().setStrip(5, 3, baseStrip, 0);

    engine::mix::RackBusParams baseBus{};
    baseBus.volume = 80;
    baseBus.pan = 0;
    baseBus.send = 40;
    baseBus.sendB = 40;
    eng->mixer().setRackBus(0, 0, baseBus, 0);
    eng->mixer().setRackBus(5, 5, baseBus, 0);

    // Trigger live voices on Rack 0 Track 3 and Rack 5 Track 3 so pitch & amp-env mod lanes are observable.
    const auto env = makeMidEnv();
    eng->voicePool().setEnvParams(0, 3, env, 120.0);
    eng->voicePool().setEnvParams(5, 3, env, 120.0);
    eng->voicePool().setGatedRacksMask(0u);
    struct ScopedSample
    {
        dsp::SampleBuffer* ptr = nullptr;
        Engine* owner = nullptr;
        ~ScopedSample()
        {
            if (owner != nullptr)
                owner->voicePool().hardStop();
            if (ptr != nullptr)
                dsp::freeSampleBuffer(ptr);
        }
    };
    dsp::SampleBuffer* rawBuf = dsp::allocateSampleBuffer(1024, 1, 44100.0);
    REQUIRE(rawBuf != nullptr);
    ScopedSample sampleGuard{rawBuf, eng.get()};
    float* ch0 = dsp::writableChannel(rawBuf, 0);
    std::fill(ch0, ch0 + 1024, 0.5f);

    engine::voice::PlaybackParams pb{};
    pb.region.length = 1024;
    pb.region.loop = true;

    engine::notes::NoteEvent ev0{};
    ev0.rack = 0;
    ev0.track = 3;
    ev0.velocity = 100;
    ev0.kind = engine::notes::NoteKind::On;
    ev0.source = engine::notes::NoteSource::Pad;
    engine::notes::NoteEvent ev5 = ev0;
    ev5.rack = 5;

    const int slot0 = eng->voicePool().trigger(ev0, 0, rawBuf, pb, env, 0.0f, true);
    const int slot5 = eng->voicePool().trigger(ev5, 0, rawBuf, pb, env, 0.0f, true);
    REQUIRE(slot0 >= 0);
    REQUIRE(slot5 >= 0);
    REQUIRE(slot0 != slot5);

    const float baseEffR0 = eng->fx().effectiveTrack(0, 3, 0, 0);
    const float baseEffR5 = eng->fx().effectiveTrack(5, 3, 0, 0);
    const int baseAtk0 = eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Attack, 40);
    const int baseHld0 = eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Hold, 60);
    const int baseDec0 = eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Decay, 40);
    const int baseSus0 = eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Sustain, 64);
    const int baseRel0 = eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Release, 40);
    const int baseAtk5 = eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Attack, 40);
    const int baseHld5 = eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Hold, 60);
    const int baseDec5 = eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Decay, 40);
    const int baseSus5 = eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Sustain, 64);
    const int baseRel5 = eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Release, 40);

    // Phase A: pitch + env attack/hold/decay via Engine::process().
    eng->lfos().setParams(
        5, 3, makeMultiLfo({ParamId::PlaybackPitch, ParamId::EnvAttack, ParamId::EnvHold, ParamId::EnvDecay}));
    runEngineBlocks(*eng, 2);

    const int lfoSrc = static_cast<int>(engine::voice::ModSource::Lfo);
    CHECK(std::fabs(eng->voicePool().slotVoice(slot5)->modCents(lfoSrc)) > 1.0f);
    CHECK(eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Attack, 40) != baseAtk5);
    CHECK(eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Hold, 60) != baseHld5);
    CHECK(eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Decay, 40) != baseDec5);

    // Rack 0 Track 3 MUST remain 100% untouched.
    CHECK(eng->voicePool().slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
    CHECK(eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Attack, 40) == baseAtk0);
    CHECK(eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Hold, 60) == baseHld0);
    CHECK(eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Decay, 40) == baseDec0);

    // Phase B: env sustain/release + track FX Fx1P1 + track volume.
    eng->lfos().setParams(
        5, 3, makeMultiLfo({ParamId::EnvSustain, ParamId::EnvRelease, ParamId::Fx1P1, ParamId::TrackVolume}));
    runEngineBlocks(*eng, 2);

    // FxSlotBank::setTrackModulation applies LFO offset to the live FxShell processor without altering
    // effectiveTrack(). Verify behaviorally by feeding identical high-frequency sine blocks into Rack 0 Track 3 and
    // Rack 5 Track 3.
    alignas(16) std::array<float, kN> fx0L{}, fx0R{}, fx5L{}, fx5R{};
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int i = 0; i < kN; ++i)
    {
        const float s = 0.5f * static_cast<float>(std::sin(kTwoPi * 4000.0 * static_cast<double>(i) / 44100.0));
        fx0L[static_cast<std::size_t>(i)] = s;
        fx0R[static_cast<std::size_t>(i)] = s;
        fx5L[static_cast<std::size_t>(i)] = s;
        fx5R[static_cast<std::size_t>(i)] = s;
    }
    {
        base::rt::ScopedRealtimeThread rt;
        eng->fx().processTrackChain(0, 3, fx0L.data(), fx0R.data());
        eng->fx().processTrackChain(5, 3, fx5L.data(), fx5R.data());
    }
    float maxDiff = 0.0f;
    for (int i = 0; i < kN; ++i)
        maxDiff = std::max(maxDiff, std::fabs(fx5L[static_cast<std::size_t>(i)] - fx0L[static_cast<std::size_t>(i)]));

    CHECK(eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Sustain, 64) != baseSus5);
    CHECK(eng->voicePool().envelopes().modulated(slot5, engine::mod::AmpEnvField::Release, 40) != baseRel5);
    CHECK(maxDiff > 1e-3f);
    CHECK(eng->fx().effectiveTrack(5, 3, 0, 0) == baseEffR5);
    CHECK(eng->mixer().applied(5, 3).volume != baseStrip.volume);

    // Phase A targets released on Rack 5 when replaced.
    CHECK(eng->voicePool().slotVoice(slot5)->modCents(lfoSrc) == 0.0f);
    // Rack 0 Track 3 MUST remain 100% untouched.
    CHECK(eng->voicePool().slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
    CHECK(eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Sustain, 64) == baseSus0);
    CHECK(eng->voicePool().envelopes().modulated(slot0, engine::mod::AmpEnvField::Release, 40) == baseRel0);
    CHECK(eng->fx().effectiveTrack(0, 3, 0, 0) == baseEffR0);
    CHECK(eng->mixer().applied(0, 3).volume == baseStrip.volume);

    // Phase C: rack volume / pan / sendA / sendB.
    eng->lfos().setParams(
        5, 3, makeMultiLfo({ParamId::RackVolume, ParamId::RackPan, ParamId::RackSendA, ParamId::RackSendB}));
    runEngineBlocks(*eng, 2);

    const auto modBus5 = eng->mixer().appliedRackBus(5);
    const auto modBus0 = eng->mixer().appliedRackBus(0);
    CHECK(modBus5.volume != baseBus.volume);
    CHECK(modBus5.pan != baseBus.pan);
    CHECK(modBus5.send != baseBus.send);
    CHECK(modBus5.sendB != baseBus.sendB);
    // Rack 0 bus MUST remain 100% untouched.
    CHECK(modBus0.volume == baseBus.volume);
    CHECK(modBus0.pan == baseBus.pan);
    CHECK(modBus0.send == baseBus.send);
    CHECK(modBus0.sendB == baseBus.sendB);
}

TEST_CASE("b7a.p0_2.fx_rack_masks_ducker_sc_and_all_scopes: per-rack duck/midi/flash, exclusive SC & all 5 scopes",
          "[b7a][engine][fx][ducker][parity]")
{
    // A. Background Rack 3 receives its own duckMask(3), triggerOffset[3], midiTrackMask(3), and rackTriggerFlash_[3]
    // while focusedRack stays 0.
    {
        FxSlotBank fx;
        banktest::build(fx);
        fx.setFocusedRack(0);

        const int duckerInsert = findTypeIndex(fx, ::fx::SlotKind::Insert, "ducker");
        REQUIRE(duckerInsert >= 0);
        REQUIRE(fx.allocateTrackChain(0, 0) >= 0);
        REQUIRE(fx.allocateTrackChain(3, 0) >= 0);
        configureDuckerParams(fx, 0, 0, 0, duckerInsert, 2);
        configureDuckerParams(fx, 3, 0, 0, duckerInsert, 2);

        RackBlockMasks masks{};
        for (auto& row : masks.triggerOffset)
            row.fill(-1);
        masks.duckMask[0] = 0u;
        masks.midiTrackMask[0] = static_cast<std::uint16_t>(1u << 2);
        masks.duckMask[3] = static_cast<std::uint16_t>(1u << 2);
        masks.triggerOffset[3][2] = 19;
        masks.midiTrackMask[3] = 0u;

        const auto idleCtx = banktest::context();
        alignas(16) std::array<float, kN> l0{}, r0{}, l3{}, r3{};
        // Settle FxShell 147-frame activation crossfade before triggering Rack 3.
        {
            base::rt::ScopedRealtimeThread rt;
            fx.beginBlock(idleCtx, false);
            for (int b = 0; b < 4; ++b)
            {
                l0.fill(0.0f);
                r0.fill(0.0f);
                l3.fill(0.0f);
                r3.fill(0.0f);
                fx.processTrackChain(0, 0, l0.data(), r0.data());
                fx.processTrackChain(3, 0, l3.data(), r3.data());
            }
        }

        const auto baseCtx = banktest::context();
        {
            base::rt::ScopedRealtimeThread rt;
            fx.beginBlock(baseCtx, masks, false);
        }

        // Focused Rack 0 sees flash 0.
        FxMeterFeed feed{};
        fx.publish(feed);
        CHECK(feed.triggerFlash == 0u);

        l0.fill(1.0f);
        r0.fill(1.0f);
        l3.fill(1.0f);
        r3.fill(1.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            fx.processTrackChain(0, 0, l0.data(), r0.data());
            fx.processTrackChain(3, 0, l3.data(), r3.data());
        }

        // Rack 0 stays completely unducked; Rack 3 ducks exactly at sample 19.
        CHECK(l0[0] == Catch::Approx(1.0f).margin(1e-5f));
        CHECK(l0[19] == Catch::Approx(1.0f).margin(1e-5f));
        CHECK(l0[kN - 1] == Catch::Approx(1.0f).margin(1e-5f));
        CHECK(l3[18] == Catch::Approx(1.0f).margin(1e-5f));
        CHECK(l3[19] < 0.05f);

        // Switching focusedRack reveals Rack 3's stored rackTriggerFlash_[3] independently.
        fx.setFocusedRack(3);
        fx.publish(feed);
        CHECK(feed.triggerFlash == static_cast<std::uint32_t>(1u << 2));
        fx.setFocusedRack(0);
        fx.publish(feed);
        CHECK(feed.triggerFlash == 0u);
    }

    // A2. End-to-end Engine::process() wiring populates Rack 3's flash without leaking onto focused Rack 0.
    {
        auto eng = std::make_unique<Engine>();
        eng->prepare(engine::EngineConfig{});
        eng->setFocusedRack(0);
        engine::notes::NoteEvent ev{};
        ev.rack = 3;
        ev.track = 2;
        ev.velocity = 100;
        ev.kind = engine::notes::NoteKind::On;
        ev.source = engine::notes::NoteSource::Pad;
        ev.frame = 13;
        REQUIRE(eng->router().push(ev));
        runProcessBlock(*eng, 1);

        FxMeterFeed feed{};
        eng->fx().publish(feed);
        CHECK(feed.triggerFlash == 0u);
        eng->setFocusedRack(3);
        eng->fx().publish(feed);
        CHECK(feed.triggerFlash == static_cast<std::uint32_t>(1u << 2));
    }

    // B. Ducker external SC triggers EXCLUSIVELY from audioTrigger (no double-trigger with legacy SOURCE).
    {
        Ducker d;
        configureDuckerUnit(d, 0, 1.0f);
        alignas(16) std::array<float, kN> l{}, r{}, sc{};
        sc.fill(0.0f);
        fx::ProcessContext ctx{44100.0, 120.0, false, 1u, {}, 0u};
        ctx.triggerOffset.fill(-1);
        ctx.triggerOffset[0] = 24;
        ctx.sidechainL = sc.data();
        ctx.sidechainR = sc.data();

        // Silent SC connected + SOURCE triggerMask active -> MUST stay idle.
        l.fill(0.5f);
        r.fill(0.5f);
        d.process(l.data(), r.data(), ctx);
        CHECK(d.state() == 0);
        CHECK(d.gain() == 1.0f);
        CHECK(l[24] == 0.5f);

        // Rising SC pulse + simultaneous triggerMask (offset 24) -> fires once at offset 0 (audioTrigger only).
        sc.fill(0.25f);
        l.fill(0.5f);
        r.fill(0.5f);
        d.process(l.data(), r.data(), ctx);
        CHECK(d.state() != 0);
        CHECK(l[0] < 0.05f);

        // Let envelope finish while SC stays high (disarmed); subsequent legacy triggerMask MUST NOT re-trigger.
        ctx.triggerMask = 0u;
        for (int blk = 0; blk < 64; ++blk)
        {
            l.fill(0.5f);
            r.fill(0.5f);
            d.process(l.data(), r.data(), ctx);
        }
        REQUIRE(d.state() == 0);
        ctx.triggerMask = 1u;
        ctx.triggerOffset[0] = 0;
        l.fill(0.5f);
        r.fill(0.5f);
        d.process(l.data(), r.data(), ctx);
        CHECK(d.state() == 0);
        CHECK(d.gain() == 1.0f);

        // Disconnecting SC restores legacy sequencer triggerMask + exact sample offset.
        ctx.sidechainL = nullptr;
        ctx.sidechainR = nullptr;
        ctx.triggerOffset[0] = 17;
        l.fill(0.5f);
        r.fill(0.5f);
        d.process(l.data(), r.data(), ctx);
        CHECK(d.state() != 0);
        CHECK(l[16] == 0.5f);
        CHECK(l[17] < 0.05f);
    }

    // C. Ducker registered for Insert | Send | Master and processes cleanly across all 5 scopes.
    {
        const auto* desc = fx::EffectRegistry::builtin().find("ducker");
        REQUIRE(desc != nullptr);
        const auto expectedSlots =
            static_cast<std::uint8_t>(static_cast<std::uint8_t>(::fx::SlotKind::Insert | ::fx::SlotKind::Send) |
                                      static_cast<std::uint8_t>(::fx::SlotKind::Master));
        CHECK(desc->slots == expectedSlots);

        FxSlotBank fx;
        SidechainGraph scGraph;
        banktest::build(fx);
        fx.setSidechainGraph(&scGraph);
        const int insIdx = findTypeIndex(fx, ::fx::SlotKind::Insert, "ducker");
        const int sendIdx = findTypeIndex(fx, ::fx::SlotKind::Send, "ducker");
        const int masterIdx = findTypeIndex(fx, ::fx::SlotKind::Master, "ducker");
        REQUIRE(insIdx >= 0);
        REQUIRE(sendIdx >= 0);
        REQUIRE(masterIdx >= 0);

        REQUIRE(fx.allocateTrackChain(0, 0) >= 0);
        configureDuckerParams(fx, 0, 0, 0, insIdx, 0);
        configureDuckerSlot(fx, rackSlot(1, 0), insIdx, 0);
        configureDuckerSlot(fx, sendASlot(0), sendIdx, 0);
        configureDuckerSlot(fx, sendBSlot(0), sendIdx, 0);
        configureDuckerSlot(fx, masterSlot(0), masterIdx, 0);

        // Per FX-050, bus slots (Send A/B, Master) strip legacy triggerMask, so feed external SC audio keys from
        // Rack 2 Track 0 (PreFader) to verify Ducker processes and genuinely ducks on Send A, Send B, and Master.
        const model::SidechainSource busSc{model::BusKind::Track, 0, model::SidechainTap::PreFader, 2};
        fx.setSidechain(sendASlot(0), busSc);
        fx.setSidechain(sendBSlot(0), busSc);
        fx.setSidechain(masterSlot(0), busSc);
        fx.flushSidechainGraph();

        // Warm up 4 blocks so FxShell (147 frames) and Send mute-smoothers settle open before measuring duck.
        auto idleCtx = banktest::context();
        alignas(16) std::array<float, kN> scSilent{}, scPulse{};
        scSilent.fill(0.0f);
        scPulse.fill(0.5f);
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 4; ++b)
            {
                scGraph.beginBlock();
                fx.beginBlock(idleCtx, false);
                scGraph.publishTrackTap(2, 0, model::SidechainTap::PreFader, scSilent.data(), scSilent.data());
                alignas(16) std::array<float, kN> wl{}, wr{};
                wl.fill(0.0f);
                wr.fill(0.0f);
                fx.processTrackChain(0, 0, wl.data(), wr.data());
                fx.processRackChain(1, wl.data(), wr.data());
                (void)fx.processSendChain(0, wl.data(), wr.data());
                (void)fx.processSendChain(1, wl.data(), wr.data());
                fx.processMasterChain(wl.data(), wr.data());
                scGraph.endBlock();
            }
        }
        RackBlockMasks masks{};
        for (auto& row : masks.triggerOffset)
            row.fill(-1);
        masks.duckMask[0] = 1u;
        masks.triggerOffset[0][0] = 0;
        masks.duckMask[1] = 1u;
        masks.triggerOffset[1][0] = 0;

        auto ctx = banktest::context();
        ctx.triggerMask = 1u;
        ctx.triggerOffset[0] = 0;
        {
            base::rt::ScopedRealtimeThread rt;
            scGraph.beginBlock();
            fx.beginBlock(ctx, masks, false);
            // Tier A -> Tier C (Send A/B, Master) reads current block N key directly.
            scGraph.publishTrackTap(2, 0, model::SidechainTap::PreFader, scPulse.data(), scPulse.data());
        }

        auto verifyScope = [&](const char* name, auto&& runFn)
        {
            INFO(name);
            alignas(16) std::array<float, kN> l{}, r{};
            l.fill(0.8f);
            r.fill(0.8f);
            {
                base::rt::ScopedRealtimeThread rt;
                runFn(l.data(), r.data());
            }
            CHECK(allFinite(l));
            CHECK(allFinite(r));
            CHECK(minSample(l) < 0.2f);
            CHECK(minSample(r) < 0.2f);
        };

        verifyScope("Track Insert", [&](float* l, float* r) { fx.processTrackChain(0, 0, l, r); });
        verifyScope("Rack Bus", [&](float* l, float* r) { fx.processRackChain(1, l, r); });
        verifyScope("Send A", [&](float* l, float* r) { (void)fx.processSendChain(0, l, r); });
        verifyScope("Send B", [&](float* l, float* r) { (void)fx.processSendChain(1, l, r); });
        verifyScope("Master", [&](float* l, float* r) { fx.processMasterChain(l, r); });
        {
            base::rt::ScopedRealtimeThread rt;
            scGraph.endBlock();
        }
    }
}

TEST_CASE("b7a.p0_3.sidechain_cross_rack_16_waves_and_bomb1_ghost_key", "[b7a][engine][sidechain][parity]")
{
    // A. srcEp.rack != dstEp.rack symmetry in both compileSparse() and legacy compile().
    {
        SidechainGraph g;
        FxMap fxMap = emptyFxMap();
        fxMap[0][0] = 0;
        fxMap[4][0] = 1;
        const int sR0T0 = sparseInsertSlot(0, 0);
        const int sR4T0 = sparseInsertSlot(1, 0);

        std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
        routes[static_cast<std::size_t>(sR4T0)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sR0T0)] = {model::BusKind::Track, 4, 0, model::SidechainTap::PostFader};
        g.compileSparse(routes, fxMap, 4);
        CHECK(g.usesPrevBlockSparse(sR4T0));
        CHECK(g.usesPrevBlockSparse(sR0T0));

        // Legacy compile(): srcEp.rack=4 feeding Rack 0 Track 0 MUST be cross-rack (N-1); same-rack forward is N.
        std::array<model::SidechainSource, kFxSlots> legacy{};
        legacy[static_cast<std::size_t>(insertSlot(0, 0))] = {model::BusKind::Track, 0, model::SidechainTap::PostFader,
                                                              4};
        legacy[static_cast<std::size_t>(insertSlot(1, 0))] = {model::BusKind::Track, 0, model::SidechainTap::PostFader,
                                                              0};
        g.compile(legacy);
        CHECK(g.usesPrevBlockSparse(insertSlot(0, 0)));
        CHECK_FALSE(g.usesPrevBlockSparse(insertSlot(1, 0)));
    }

    // B. All 16 racks sort their own trackWaves[r] intra-tier DAG in block N regardless of focusedRack.
    {
        SidechainGraph g;
        FxMap fxMap = emptyFxMap();
        std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
        for (int r = 0; r < base::kRacks; ++r)
        {
            const int c0 = r * 3;
            const int c1 = c0 + 1;
            const int c2 = c0 + 2;
            fxMap[static_cast<std::size_t>(r)][0] = static_cast<std::int8_t>(c0);
            fxMap[static_cast<std::size_t>(r)][1] = static_cast<std::int8_t>(c1);
            fxMap[static_cast<std::size_t>(r)][2] = static_cast<std::int8_t>(c2);
            routes[static_cast<std::size_t>(sparseInsertSlot(c1, 0))] = {
                model::BusKind::Track, static_cast<std::int8_t>(r), 0, model::SidechainTap::PostFader};
            routes[static_cast<std::size_t>(sparseInsertSlot(c2, 0))] = {
                model::BusKind::Track, static_cast<std::int8_t>(r), 1, model::SidechainTap::PostFader};
        }

        for (const int focused : {0, 11})
        {
            g.compileSparse(routes, fxMap, focused);
            for (int r = 0; r < base::kRacks; ++r)
            {
                INFO("focused=" << focused << " rack=" << r);
                const int c1 = r * 3 + 1;
                const int c2 = r * 3 + 2;
                CHECK_FALSE(g.usesPrevBlockSparse(sparseInsertSlot(c1, 0)));
                CHECK_FALSE(g.usesPrevBlockSparse(sparseInsertSlot(c2, 0)));
                CHECK(g.trackWaveCount(r) >= 3);
                CHECK(waveOfTrack(g, r, 0) < waveOfTrack(g, r, 1));
                CHECK(waveOfTrack(g, r, 1) < waveOfTrack(g, r, 2));
            }
        }
    }

    // C. BOMB #1 (BusKind::Track scope per Mixer.cpp:238-246): muting Rack 2 silences a PostFader key sourced from
    // Track 0 of Rack 2 feeding Rack 5, while PreFader and PostInsert ghost keys keep feeding Rack 5 cleanly.
    {
        SidechainGraph graph;
        FxSlotBank fx;
        banktest::build(fx);
        fx.setSidechainGraph(&graph);
        fx.setFocusedRack(0);

        const int duckerType = findTypeIndex(fx, ::fx::SlotKind::Insert, "ducker");
        REQUIRE(duckerType >= 0);
        REQUIRE(fx.allocateTrackChain(2, 0) >= 0);
        REQUIRE(fx.allocateTrackChain(5, 0) >= 0); // PostFader consumer
        REQUIRE(fx.allocateTrackChain(5, 1) >= 0); // PreFader consumer
        REQUIRE(fx.allocateTrackChain(5, 2) >= 0); // PostInsert consumer
        configureDuckerParams(fx, 5, 0, 0, duckerType, 0);
        configureDuckerParams(fx, 5, 1, 0, duckerType, 0);
        configureDuckerParams(fx, 5, 2, 0, duckerType, 0);

        const model::SidechainSource srcPost{model::BusKind::Track, 0, model::SidechainTap::PostFader, 2};
        const model::SidechainSource srcPre{model::BusKind::Track, 0, model::SidechainTap::PreFader, 2};
        const model::SidechainSource srcPostIns{model::BusKind::Track, 0, model::SidechainTap::PostInsert, 2};
        REQUIRE(fx.setTrackSidechain(5, 0, 0, srcPost));
        REQUIRE(fx.setTrackSidechain(5, 1, 0, srcPre));
        REQUIRE(fx.setTrackSidechain(5, 2, 0, srcPostIns));
        fx.flushSidechainGraph();

        CHECK(graph.ghostKeyMask(2) == 1u);
        CHECK((graph.ghostKeyRacksMask() & (1u << 2)) != 0u);

        engine::mix::Mixer mixer;
        mixer.prepare(44100.0, kN);
        mixer.setSidechainGraph(&graph);
        engine::mix::StripParams srcStrip{};
        srcStrip.volume = 100;
        srcStrip.mute = true; // enter Mixer.cpp:238-246 muted ghost-key branch
        mixer.setStrip(2, 0, srcStrip, 0);
        engine::mix::RackBusParams mutedRack{};
        mutedRack.mute = true;
        mixer.setRackBus(2, 2, mutedRack, 0);
        mixer.prepare(44100.0, kN); // settle mute ramps closed

        std::array<std::uint16_t, base::kRacks> mutedTracks{};
        mutedTracks[2] = 1u;
        graph.setMutedMask(static_cast<std::uint16_t>(1u << 2), mutedTracks);

        engine::StereoBlock blk{};
        engine::StereoBlock sendA{};
        engine::StereoBlock sendB{};
        alignas(16) std::array<float, kN * engine::mix::kernels::kLanes> gainsScratch{};
        alignas(16) std::array<float, kN> muteScratch{};
        engine::mix::Mixer::TrackResult tr{};
        for (int i = 0; i < kN; ++i)
        {
            blk.l[i] = 0.6f;
            blk.r[i] = 0.6f;
        }

        const auto ctx = banktest::context();
        const float* kPostL = nullptr;
        const float* kPostR = nullptr;
        const float* kPreL = nullptr;
        const float* kPreR = nullptr;
        const float* kInsL = nullptr;
        const float* kInsR = nullptr;
        alignas(16) std::array<float, kN> lPost{}, rPost{}, lPre{}, rPre{}, lIns{}, rIns{};
        lPost.fill(0.8f);
        rPost.fill(0.8f);
        lPre.fill(0.8f);
        rPre.fill(0.8f);
        lIns.fill(0.8f);
        rIns.fill(0.8f);
        {
            base::rt::ScopedRealtimeThread rt;
            // Warm up 4 blocks so FxShell activation crossfade (147 frames) settles open.
            for (int b = 0; b < 4; ++b)
            {
                graph.beginBlock();
                fx.beginBlock(ctx, false);
                alignas(16) std::array<float, kN> wl{}, wr{};
                wl.fill(0.0f);
                wr.fill(0.0f);
                fx.processTrackChain(5, 0, wl.data(), wr.data());
                wl.fill(0.0f);
                wr.fill(0.0f);
                fx.processTrackChain(5, 1, wl.data(), wr.data());
                wl.fill(0.0f);
                wr.fill(0.0f);
                fx.processTrackChain(5, 2, wl.data(), wr.data());
                graph.endBlock();
            }

            // Block N: publish Rack 2 Track 0 ghost taps (PreFader & PostInsert = 0.6f, PostFader = nullptr).
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            mixer.stripTrackCell(2, 0, blk, sendA, &sendB, gainsScratch.data(), muteScratch.data(), &fx, nullptr,
                                 nullptr, true, graph.hasGhostKey(2, 0), tr);
            graph.endBlock();

            // Block N+1: consume cross-rack N-1 keys on Rack 5 (keep Catch2 assertions outside RT scope!).
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            graph.resolveKeySparse(fx.insertSlotForRack(5, 0, 0), kPostL, kPostR);
            graph.resolveKeySparse(fx.insertSlotForRack(5, 1, 0), kPreL, kPreR);
            graph.resolveKeySparse(fx.insertSlotForRack(5, 2, 0), kInsL, kInsR);
            fx.processTrackChain(5, 0, lPost.data(), rPost.data());
            fx.processTrackChain(5, 1, lPre.data(), rPre.data());
            fx.processTrackChain(5, 2, lIns.data(), rIns.data());
            graph.endBlock();
        }
        REQUIRE(kPostL != nullptr);
        REQUIRE(kPreL != nullptr);
        REQUIRE(kInsL != nullptr);
        CHECK(kPostL[0] == 0.0f);
        CHECK(kPreL[0] == Catch::Approx(0.6f));
        CHECK(kInsL[0] == Catch::Approx(0.6f));
        CHECK(minSample(lPost) == Catch::Approx(0.8f).margin(1e-5f)); // silenced PostFader key never ducks
        CHECK(minSample(lPre) < 0.1f);                                // PreFader ghost key ducks cleanly
        CHECK(minSample(lIns) < 0.1f);                                // PostInsert ghost key ducks cleanly
    }

    // C2. Engine::stepTransport() keeps muted ghost-key Rack 2 alive for voices while keeping MIDI gated.
    {
        auto eng = std::make_unique<Engine>();
        eng->prepare(engine::EngineConfig{});
        REQUIRE(eng->fx().allocateTrackChain(5, 0) >= 0);
        const model::SidechainSource srcPre{model::BusKind::Track, 0, model::SidechainTap::PreFader, 2};
        REQUIRE(eng->fx().setTrackSidechain(5, 0, 0, srcPre));

        engine::mix::RackBusParams mutedRack{};
        mutedRack.mute = true;
        eng->mixer().setRackBus(2, 2, mutedRack, 0);
        runEngineBlocks(*eng, 2);

        CHECK((eng->emitRacksMask() & (1u << 2)) != 0u);
        CHECK((eng->voicePool().gatedRacksMask() & (1u << 2)) == 0u);
        CHECK((eng->midi().gatedRacksMask() & (1u << 2)) != 0u);
    }
}

TEST_CASE("b7a.p1_2.midi_last_scene_per_rack_bank_program: background racks emit independent Bank/Program",
          "[b7a][engine][midi_rt][parity]")
{
    miditest::Rig r;
    r.e->router().setFocusedRack(0);
    r.midi().setEnable(true, engine::midi_rt::Enable::NoteCc, true);
    r.midi().setUnitOutPorts(0x1u);
    r.midi().setMapMode(true, 0u); // BY TRACK

    // Configure distinct channels & Bank/Program on Rack 0, Rack 2, and Rack 5 (Track 0 on each).
    r.midi().setOutRackTrackChannel(0, 0, 1); // CH 1 -> nibble 0
    r.midi().setOutRackTrackChannel(2, 0, 3); // CH 3 -> nibble 2
    r.midi().setOutRackTrackChannel(5, 0, 6); // CH 6 -> nibble 5

    engine::midi_rt::TxTrack tx0{};
    tx0.bankMsb = 11;
    tx0.bankLsb = 21;
    tx0.program = 31;
    engine::midi_rt::TxTrack tx2{};
    tx2.bankMsb = 12;
    tx2.bankLsb = 22;
    tx2.program = 32;
    engine::midi_rt::TxTrack tx5{};
    tx5.bankMsb = 15;
    tx5.bankLsb = 25;
    tx5.program = 35;
    r.midi().setTrack(0, 0, tx0);
    r.midi().setTrack(2, 0, tx2);
    r.midi().setTrack(5, 0, tx5);

    // 1. Only Rack 0 is MIDI-active initially.
    r.setType(0, model::TrackType::Midi, 0);
    r.blocks(2);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 0) == 1);
    CHECK(hasChannelMessage(r.sent(0xB0, 0), 0, 0, 11));
    CHECK(hasChannelMessage(r.sent(0xB0, 0), 0, 32, 21));
    CHECK(hasChannelMessage(r.sent(0xC0, 0), 0, 31));
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 2) == 0);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 5) == 0);

    // 2. Activate background Rack 2 while focusedRack stays 0: emits Rack 2 Bank/Program only (no duplicate Rack
    // 0).
    r.clear();
    r.setType(0, model::TrackType::Midi, 2);
    r.blocks(2);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 0) == 0);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 2) == 1);
    CHECK(hasChannelMessage(r.sent(0xB0, 0), 2, 0, 12));
    CHECK(hasChannelMessage(r.sent(0xB0, 0), 2, 32, 22));
    CHECK(hasChannelMessage(r.sent(0xC0, 0), 2, 32));
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 5) == 0);

    // 3. Activate background Rack 5 while focusedRack stays 0: emits Rack 5 Bank/Program only.
    r.clear();
    r.setType(0, model::TrackType::Midi, 5);
    r.blocks(2);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 0) == 0);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 2) == 0);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 5) == 1);
    CHECK(hasChannelMessage(r.sent(0xB0, 0), 5, 0, 15));
    CHECK(hasChannelMessage(r.sent(0xB0, 0), 5, 32, 25));
    CHECK(hasChannelMessage(r.sent(0xC0, 0), 5, 35));

    // 4. Disable then re-enable Rack 2: lastScene_[2] resets to -1 and re-emits Rack 2 only.
    r.clear();
    r.setType(0, model::TrackType::Sample, 2);
    r.blocks(2);
    r.setType(0, model::TrackType::Midi, 2);
    r.blocks(2);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 0) == 0);
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 2) == 1);
    CHECK(hasChannelMessage(r.sent(0xC0, 0), 2, 32));
    CHECK(countProgramChangesForChannel(r.sent(0xC0, 0), 5) == 0);
}
