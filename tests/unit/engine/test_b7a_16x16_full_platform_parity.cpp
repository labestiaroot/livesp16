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

namespace
{
struct PlugModCapture
{
    struct TrackRec
    {
        int rack = -1;
        int track = -1;
        engine::mod::StripPlugMod ev{};
    };
    struct FxRec
    {
        int fxSlot = -1;
        engine::mod::StripPlugMod ev{};
    };
    static constexpr std::size_t kCap = 64;
    std::array<TrackRec, kCap> trackEvents{};
    std::array<FxRec, kCap> fxEvents{};
    std::size_t trackCount = 0;
    std::size_t fxCount = 0;

    void clear() noexcept
    {
        trackCount = 0;
        fxCount = 0;
    }

    static void pushTrack(void* user, int rack, int track, const engine::mod::StripPlugMod& ev) noexcept
    {
        auto* self = static_cast<PlugModCapture*>(user);
        if (self != nullptr && self->trackCount < kCap)
            self->trackEvents[self->trackCount++] = TrackRec{rack, track, ev};
    }

    static void pushFx(void* user, int fxSlot, const engine::mod::StripPlugMod& ev) noexcept
    {
        auto* self = static_cast<PlugModCapture*>(user);
        if (self != nullptr && self->fxCount < kCap)
            self->fxEvents[self->fxCount++] = FxRec{fxSlot, ev};
    }
};

constexpr float kUtilUnityGain = 5.0f / 7.0f;

engine::BlockContext makeLfoBlockCtx(double ppqStart, double ppqEnd, double bpm = 120.0, bool playing = true,
                                     bool started = false) noexcept
{
    engine::BlockContext ctx{};
    ctx.sampleRate = 44100.0;
    ctx.frames = kN;
    ctx.ppqStart = ppqStart;
    ctx.ppqEnd = ppqEnd;
    ctx.bpm = bpm;
    ctx.playing = playing;
    ctx.startedThisBlock = started;
    return ctx;
}

engine::mod::LfoTargetSlot makeCatSlot(ParamId dest, std::int8_t depth = 80) noexcept
{
    engine::mod::LfoTargetSlot slot{};
    slot.kind = LfoTargetKind::Catalogue;
    slot.dest = dest;
    slot.depth = depth;
    return slot;
}

engine::mod::LfoTargetSlot makeClapSlot(LfoTargetKind kind, std::uint8_t fxUnit, std::uint32_t clapParamId,
                                        std::int8_t depth = 80) noexcept
{
    engine::mod::LfoTargetSlot slot{};
    slot.kind = kind;
    slot.dest = engine::mod::kNoDest;
    slot.fxUnit = fxUnit;
    slot.clapParamId = clapParamId;
    slot.depth = depth;
    return slot;
}

LfoParams makeSingleLfo(ParamId dest, std::uint8_t depth = 100, bool sync = false, bool bypass = false) noexcept
{
    LfoParams p{};
    p.shape = LfoShape::Square;
    p.speed = 0.0f;
    p.depth = depth;
    p.phase = 0;
    p.mode = model::LfoTriggerMode::Free;
    p.triggerOn = model::LfoTriggerOn::Pad;
    p.sync = sync;
    p.bypass = bypass;
    p.destination = dest;
    for (auto& slot : p.targets)
    {
        slot.kind = LfoTargetKind::Catalogue;
        slot.dest = engine::mod::kNoDest;
        slot.depth = 0;
    }
    return p;
}

LfoParams makeSlotsLfo(std::array<engine::mod::LfoTargetSlot, model::kLfoTargets> slots,
                       LfoShape shape = LfoShape::Square, float speed = 0.0f, std::uint8_t depth = 100,
                       std::uint8_t phase = 0, bool sync = false, bool bypass = false) noexcept
{
    LfoParams p{};
    p.shape = shape;
    p.speed = speed;
    p.depth = depth;
    p.phase = phase;
    p.mode = model::LfoTriggerMode::Free;
    p.triggerOn = model::LfoTriggerOn::Pad;
    p.sync = sync;
    p.bypass = bypass;
    p.destination = engine::mod::kNoDest;
    p.targets = slots;
    return p;
}

void setUtilityUnityTrack(FxSlotBank& bank, int rack, int track, int unit, int utilType) noexcept
{
    REQUIRE(bank.setTrackType(rack, track, unit, utilType));
    REQUIRE(bank.setTrackKnob(rack, track, unit, utilType, 0, kUtilUnityGain));
    REQUIRE(bank.setTrackKnob(rack, track, unit, utilType, 1, 0.5f));
    REQUIRE(bank.setTrackKnob(rack, track, unit, utilType, 3, 0.5f));
    REQUIRE(bank.setTrackKnob(rack, track, unit, utilType, 4, 0.0f));
    REQUIRE(bank.setTrackKnob(rack, track, unit, utilType, 5, 0.5f));
}

void setUtilityUnitySlot(FxSlotBank& bank, int logicalSlot, int utilType) noexcept
{
    bank.setType(logicalSlot, utilType);
    bank.setKnob(logicalSlot, utilType, 0, kUtilUnityGain);
    bank.setKnob(logicalSlot, utilType, 1, 0.5f);
    bank.setKnob(logicalSlot, utilType, 3, 0.5f);
    bank.setKnob(logicalSlot, utilType, 4, 0.0f);
    bank.setKnob(logicalSlot, utilType, 5, 0.5f);
}

void warmUtilityScopes(FxSlotBank& bank) noexcept
{
    const auto ctx = banktest::context();
    alignas(16) std::array<float, kN> wl{}, wr{};
    base::rt::ScopedRealtimeThread rt;
    bank.beginBlock(ctx, false);
    for (int blk = 0; blk < 4; ++blk)
    {
        wl.fill(0.0f);
        wr.fill(0.0f);
        bank.processTrackChain(0, 0, wl.data(), wr.data());
        wl.fill(0.0f);
        wr.fill(0.0f);
        bank.processTrackChain(2, 0, wl.data(), wr.data());
        wl.fill(0.0f);
        wr.fill(0.0f);
        bank.processTrackChain(2, 11, wl.data(), wr.data());
        wl.fill(0.0f);
        wr.fill(0.0f);
        bank.processRackChain(0, wl.data(), wr.data());
        wl.fill(0.0f);
        wr.fill(0.0f);
        bank.processRackChain(2, wl.data(), wr.data());
        wl.fill(0.0f);
        wr.fill(0.0f);
        (void)bank.processSendChain(0, wl.data(), wr.data());
        wl.fill(0.0f);
        wr.fill(0.0f);
        (void)bank.processSendChain(1, wl.data(), wr.data());
    }
}

float measureTrackDc(FxSlotBank& bank, int rack, int track) noexcept
{
    alignas(16) std::array<float, kN> wl{}, wr{};
    base::rt::ScopedRealtimeThread rt;
    for (int blk = 0; blk < 2; ++blk)
    {
        wl.fill(0.5f);
        wr.fill(0.5f);
        bank.processTrackChain(rack, track, wl.data(), wr.data());
    }
    return wl[kN - 1];
}

float measureRackDc(FxSlotBank& bank, int rack) noexcept
{
    alignas(16) std::array<float, kN> wl{}, wr{};
    base::rt::ScopedRealtimeThread rt;
    for (int blk = 0; blk < 2; ++blk)
    {
        wl.fill(0.5f);
        wr.fill(0.5f);
        bank.processRackChain(rack, wl.data(), wr.data());
    }
    return wl[kN - 1];
}

float measureSendDc(FxSlotBank& bank, int bus) noexcept
{
    alignas(16) std::array<float, kN> wl{}, wr{};
    base::rt::ScopedRealtimeThread rt;
    for (int blk = 0; blk < 2; ++blk)
    {
        wl.fill(0.5f);
        wr.fill(0.5f);
        (void)bank.processSendChain(bus, wl.data(), wr.data());
    }
    return wl[kN - 1];
}

engine::mod::AmpEnvParams makeBgTestEnv() noexcept
{
    engine::mod::AmpEnvParams env{};
    env.bypass = false;
    env.velocity = 64;
    env.attack = 40;
    env.hold = 60;
    env.decay = 40;
    env.sustain = 64;
    env.release = 40;
    return env;
}

struct BgLfoFixture
{
    FxSlotBank fx;
    engine::sources::SourceBank sources;
    engine::voice::GlobalVoicePool pool;
    engine::mix::Mixer mixer;
    TrackModSink sink;
    engine::mod::LfoStage stage;
    dsp::SampleBuffer* sampleBuf = nullptr;
    engine::mod::AmpEnvParams env = makeBgTestEnv();
    engine::mix::StripParams baseStrip{};
    engine::mix::RackBusParams baseBus{};

    BgLfoFixture()
    {
        banktest::build(fx, 44100.0);
        fx.setFocusedRack(0);
        pool.prepare(44100.0, kN);
        pool.setGatedRacksMask(0u);
        sources.prepare(44100.0, kN);
        sources.setVoicePool(&pool);
        sources.setFocusedRack(0);
        mixer.prepare(44100.0, kN);
        mixer.setScene(0, 0);
        sink.attach(&sources, &mixer);
        sink.setRack(-1);
        stage.prepare(44100.0);

        baseStrip.volume = 50;
        baseStrip.pan = 0;
        baseStrip.send = 20;
        baseStrip.sendB = 20;
        baseBus.volume = 50;
        baseBus.pan = 0;
        baseBus.send = 20;
        baseBus.sendB = 20;
        for (const int rack : {0, 1, 2, 3, 4})
        {
            mixer.setRackBus(rack, rack, baseBus, 0);
            for (int t = 0; t < base::kTracks; ++t)
            {
                mixer.setStrip(rack, t, baseStrip, 0);
                pool.setEnvParams(rack, t, env, 120.0);
            }
        }
        mixer.prepare(44100.0, kN);

        sampleBuf = dsp::allocateSampleBuffer(1024, 1, 44100.0);
        REQUIRE(sampleBuf != nullptr);
        float* ch0 = dsp::writableChannel(sampleBuf, 0);
        std::fill(ch0, ch0 + 1024, 0.5f);
    }

    ~BgLfoFixture()
    {
        pool.hardStop();
        if (sampleBuf != nullptr)
            dsp::freeSampleBuffer(sampleBuf);
    }

    BgLfoFixture(const BgLfoFixture&) = delete;
    BgLfoFixture& operator=(const BgLfoFixture&) = delete;

    int triggerVoice(int rack, int track) noexcept
    {
        engine::voice::PlaybackParams pb{};
        pb.region.length = 1024;
        pb.region.loop = true;
        engine::notes::NoteEvent ev{};
        ev.rack = static_cast<std::uint8_t>(rack);
        ev.track = static_cast<std::uint8_t>(track);
        ev.velocity = 100;
        ev.kind = engine::notes::NoteKind::On;
        ev.source = engine::notes::NoteSource::Pad;
        return pool.trigger(ev, 0, sampleBuf, pb, env, 0.0f, true);
    }
};
} // namespace

TEST_CASE("b7a.lfo_bg.prepare_sync_table_and_masks: early return, SyncTable dirty fill, and background masks",
          "[b7a][engine][lfo][parity]")
{
    auto fix = std::make_unique<BgLfoFixture>();
    fix->stage.prepare(48000.0);
    const int slot0 = fix->triggerVoice(0, 0);
    const int slot2t0 = fix->triggerVoice(2, 0);
    const int slot2t1 = fix->triggerVoice(2, 1);
    const int slot3t0 = fix->triggerVoice(3, 0);
    REQUIRE(slot0 >= 0);
    REQUIRE(slot2t0 >= 0);
    REQUIRE(slot2t1 >= 0);
    REQUIRE(slot3t0 >= 0);

    PlugModCapture cap;
    const int lfoSrc = static_cast<int>(engine::voice::ModSource::Lfo);
    const auto ctx0 = makeLfoBlockCtx(0.0, 0.125, 120.0, true, true);

    // candidateRacks == 0 early return on a freshly prepared LfoStage.
    fix->stage.processBackgroundRacks(ctx0, 0, {}, fix->fx, fix->sink, &PlugModCapture::pushTrack,
                                      &PlugModCapture::pushFx, &cap);
    CHECK(cap.trackCount == 0u);
    CHECK(cap.fxCount == 0u);
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) == 0.0f);

    // setSyncTable(): unchanged is no-op; switching to Musical triggers bgDirty_.fill(0xFFFFu).
    fix->stage.setSyncTable(model::lfo::SyncTable::Steps);
    CHECK(fix->stage.syncTable() == model::lfo::SyncTable::Steps);
    fix->stage.setSyncTable(model::lfo::SyncTable::Musical);
    CHECK(fix->stage.syncTable() == model::lfo::SyncTable::Musical);

    // Bypassed multi-target -> bgActive = false (plus identical setParams early return).
    const auto activeMulti =
        makeSlotsLfo({makeCatSlot(ParamId::PlaybackPitch, 80), makeCatSlot(engine::mod::kNoDest, 0),
                      makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)});
    auto bypassedMulti = activeMulti;
    bypassedMulti.bypass = true;
    fix->stage.setParams(2, 0, bypassedMulti);
    fix->stage.setParams(2, 0, bypassedMulti); // cur == p early return
    fix->stage.processBackgroundRacks(ctx0, 0, {}, fix->fx, fix->sink, &PlugModCapture::pushTrack,
                                      &PlugModCapture::pushFx, &cap);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) == 0.0f);

    // Multi-target with all inactive slots -> bgActive = false.
    const auto inactiveMulti =
        makeSlotsLfo({makeCatSlot(engine::mod::kNoDest, 80), makeCatSlot(engine::mod::kNoDest, 0),
                      makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)});
    fix->stage.setParams(2, 0, inactiveMulti);
    fix->stage.processBackgroundRacks(ctx0, 0, {}, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) == 0.0f);

    // Multi-target with active slot but depth == 0 -> bgActive = false.
    const auto zeroDepthMulti =
        makeSlotsLfo({makeCatSlot(ParamId::PlaybackPitch, 0), makeCatSlot(engine::mod::kNoDest, 0),
                      makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)});
    fix->stage.setParams(2, 0, zeroDepthMulti);
    fix->stage.processBackgroundRacks(ctx0, 0, {}, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) == 0.0f);

    // Single-target with kNoDest and depth == 0 -> bgActive = false.
    fix->stage.setParams(2, 1, makeSingleLfo(engine::mod::kNoDest, 100));
    fix->stage.setParams(2, 1, makeSingleLfo(ParamId::PlaybackPitch, 0));
    fix->stage.processBackgroundRacks(ctx0, 0, {}, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc) == 0.0f);

    // Active multi-target on (2, 0) and active single-target on (2, 1) -> both modulate; Rack 0 untouched.
    fix->stage.setParams(2, 0, activeMulti);
    fix->stage.setParams(2, 1, makeSingleLfo(ParamId::PlaybackPitch, 100));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.125, 0.25, 120.0, true, false), 0, {}, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) > 100.0f);
    CHECK(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc) > 100.0f);
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);

    // Turn off (2, 1) while (2, 0) stays active -> Rack 2 stays active.
    fix->stage.setParams(2, 1, makeSingleLfo(ParamId::PlaybackPitch, 0));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.25, 0.375, 120.0, true, false), 0, {}, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) > 100.0f);
    CHECK(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc) == 0.0f);

    // Turn off last active track on Rack 2 while bgAppliedMask_[2] is still non-zero -> stays scheduled to release.
    fix->stage.setParams(2, 0, bypassedMulti);
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.375, 0.5, 120.0, true, false), 0, {}, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);

    // Turn on then turn off last active track on Rack 3 BEFORE processBackgroundRacks -> clears bgActiveRacksMask_.
    fix->stage.setParams(3, 0, makeSingleLfo(ParamId::PlaybackPitch, 100));
    fix->stage.setParams(3, 0, makeSingleLfo(ParamId::PlaybackPitch, 0));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.5, 0.625, 120.0, true, false), 0, {}, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot3t0)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
}

TEST_CASE("b7a.lfo_bg.focus_transition_release_all_scopes_and_clap: focus handoff releases dup, FX, sink & CLAP",
          "[b7a][engine][lfo][parity]")
{
    auto fix = std::make_unique<BgLfoFixture>();
    const int utilIns = findTypeIndex(fix->fx, ::fx::SlotKind::Insert, "utility");
    const int utilSend = findTypeIndex(fix->fx, ::fx::SlotKind::Send, "utility");
    REQUIRE(utilIns >= 0);
    REQUIRE(utilSend >= 0);

    REQUIRE(fix->fx.allocateTrackChain(0, 0) >= 0);
    REQUIRE(fix->fx.allocateTrackChain(2, 0) >= 0);
    setUtilityUnityTrack(fix->fx, 0, 0, 0, utilIns);
    setUtilityUnityTrack(fix->fx, 2, 0, 0, utilIns);
    setUtilityUnitySlot(fix->fx, rackSlot(0, 0), utilIns);
    setUtilityUnitySlot(fix->fx, rackSlot(2, 0), utilIns);
    setUtilityUnitySlot(fix->fx, sendASlot(0), utilSend);
    setUtilityUnitySlot(fix->fx, sendBSlot(0), utilSend);
    warmUtilityScopes(fix->fx);

    const int slot0 = fix->triggerVoice(0, 1);
    const int slot2 = fix->triggerVoice(2, 1);
    const int slot3 = fix->triggerVoice(3, 0);
    REQUIRE(slot0 >= 0);
    REQUIRE(slot2 >= 0);
    REQUIRE(slot3 >= 0);
    const int lfoSrc = static_cast<int>(engine::voice::ModSource::Lfo);

    // Rack 2 Track 0: duplicate Fx1P1 (hits dupPrev on focus release) + RackFx1P1 + SendAFx1P1.
    fix->stage.setParams(2, 0,
                         makeSlotsLfo({makeCatSlot(ParamId::Fx1P1, 20), makeCatSlot(ParamId::Fx1P1, 10),
                                       makeCatSlot(ParamId::RackFx1P1, 20), makeCatSlot(ParamId::SendAFx1P1, 20)}));
    // Rack 2 Track 1: SendBFx1P1 + PlaybackPitch + ClapFx + ClapTrack.
    fix->stage.setParams(2, 1,
                         makeSlotsLfo({makeCatSlot(ParamId::SendBFx1P1, 20), makeCatSlot(ParamId::PlaybackPitch, 80),
                                       makeClapSlot(LfoTargetKind::ClapFx, 0, 101u, 80),
                                       makeClapSlot(LfoTargetKind::ClapTrack, 0, 202u, 80)}));
    // Rack 2 Track 2: unleased Track FX slot (bgAppliedTarget_ holds Fx1P1 with prevFx == -1).
    fix->stage.setParams(2, 2,
                         makeSlotsLfo({makeCatSlot(ParamId::Fx1P1, 50), makeCatSlot(engine::mod::kNoDest, 0),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)}));

    PlugModCapture cap;
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.0, 0.125, 120.0, true, true), 0, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);

    CHECK(measureTrackDc(fix->fx, 2, 0) > 0.6f);
    CHECK(measureRackDc(fix->fx, 2) > 0.6f);
    CHECK(measureSendDc(fix->fx, 0) > 0.6f);
    CHECK(measureSendDc(fix->fx, 1) > 0.6f);
    CHECK(fix->pool.slotVoice(slot2)->modCents(lfoSrc) > 100.0f);
    REQUIRE(cap.fxCount == 1u);
    CHECK(cap.fxEvents[0].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.fxEvents[0].ev.clapId == 101u);
    REQUIRE(cap.trackCount == 1u);
    CHECK(cap.trackEvents[0].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.trackEvents[0].ev.clapId == 202u);

    // Rack 0 stays completely untouched.
    CHECK(measureTrackDc(fix->fx, 0, 0) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(measureRackDc(fix->fx, 0) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);

    // Transition focus to Rack 2: every background-applied FX/sink/CLAP target on Rack 2 MUST release.
    cap.clear();
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.125, 0.25, 120.0, true, false), 2, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    CHECK(measureTrackDc(fix->fx, 2, 0) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(measureRackDc(fix->fx, 2) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(measureSendDc(fix->fx, 0) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(measureSendDc(fix->fx, 1) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(fix->pool.slotVoice(slot2)->modCents(lfoSrc) == 0.0f);
    REQUIRE(cap.fxCount == 1u);
    CHECK(cap.fxEvents[0].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.fxEvents[0].ev.scope == engine::mod::StripPlugScope::FxSlot);
    CHECK(cap.fxEvents[0].ev.scene == 2u);
    CHECK(cap.fxEvents[0].ev.track == 1u);
    CHECK(cap.fxEvents[0].ev.clapId == 101u);
    CHECK(cap.fxEvents[0].fxSlot == engine::fxbank::insertSlot(1, 0));
    REQUIRE(cap.trackCount == 1u);
    CHECK(cap.trackEvents[0].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.trackEvents[0].ev.scope == engine::mod::StripPlugScope::TrackInstrument);
    CHECK(cap.trackEvents[0].ev.scene == 2u);
    CHECK(cap.trackEvents[0].ev.track == 1u);
    CHECK(cap.trackEvents[0].ev.clapId == 202u);

    // Second pass at focusedScene = 2 emits zero duplicate releases (bgAppliedMask_[2] cleared).
    cap.clear();
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.25, 0.375, 120.0, true, false), 2, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    CHECK(cap.fxCount == 0u);
    CHECK(cap.trackCount == 0u);

    // Rack 3 focus transition with nullptr callbacks covers null-callback branches during focus release.
    fix->stage.setParams(
        3, 0,
        makeSlotsLfo({makeCatSlot(ParamId::PlaybackPitch, 80), makeClapSlot(LfoTargetKind::ClapFx, 1, 303u, 80),
                      makeClapSlot(LfoTargetKind::ClapTrack, 0, 404u, 80), makeCatSlot(engine::mod::kNoDest, 0)}));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.375, 0.5, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      nullptr, nullptr, nullptr);
    CHECK(fix->pool.slotVoice(slot3)->modCents(lfoSrc) > 100.0f);
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.5, 0.625, 120.0, true, false), 3, {}, fix->fx, fix->sink,
                                      nullptr, nullptr, nullptr);
    CHECK(fix->pool.slotVoice(slot3)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
}

TEST_CASE("b7a.lfo_bg.events_locks_hold_and_trigger_modes: locks, hold, triggers, sync/free, shapes & lockScale",
          "[b7a][engine][lfo][parity]")
{
    auto fix = std::make_unique<BgLfoFixture>();
    const int slot0 = fix->triggerVoice(0, 0);
    const int slot2t0 = fix->triggerVoice(2, 0);
    const int slot2t1 = fix->triggerVoice(2, 1);
    const int slot2t2 = fix->triggerVoice(2, 2);
    const int slot2t3 = fix->triggerVoice(2, 3);
    const int slot2t6 = fix->triggerVoice(2, 6);
    const int slot2t7 = fix->triggerVoice(2, 7);
    REQUIRE(slot0 >= 0);
    REQUIRE(slot2t0 >= 0);
    REQUIRE(slot2t1 >= 0);
    REQUIRE(slot2t2 >= 0);
    REQUIRE(slot2t3 >= 0);
    REQUIRE(slot2t6 >= 0);
    REQUIRE(slot2t7 >= 0);

    const int lfoSrc = static_cast<int>(engine::voice::ModSource::Lfo);
    const int kSpd = static_cast<int>(model::LockSlot::LfoSpeed);
    const int kDep = static_cast<int>(model::LockSlot::LfoDepth);
    const int kPhs = static_cast<int>(model::LockSlot::LfoPhase);

    // Track 0: multi-target, Retrigger on Pad, sync=true, Triangle.
    auto p0 = makeSlotsLfo({makeCatSlot(ParamId::PlaybackPitch, 80), makeCatSlot(ParamId::EnvAttack, 80),
                            makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                           LfoShape::Triangle, 32.0f, 100, 0, true, false);
    p0.mode = model::LfoTriggerMode::Retrigger;
    p0.triggerOn = model::LfoTriggerOn::Pad;
    fix->stage.setParams(2, 0, p0);

    // Track 1: single-target, OneShot on Step, free speed, SawDown.
    auto p1 = makeSingleLfo(ParamId::PlaybackPitch, 100, false, false);
    p1.shape = LfoShape::SawDown;
    p1.speed = 60.0f;
    p1.phase = 16;
    p1.mode = model::LfoTriggerMode::OneShot;
    p1.triggerOn = model::LfoTriggerOn::Step;
    fix->stage.setParams(2, 1, p1);

    // Track 2: single-target, Free, Both, Square.
    auto p2 = makeSingleLfo(ParamId::PlaybackPitch, 100, false, false);
    p2.shape = LfoShape::Square;
    p2.speed = 10.0f;
    p2.mode = model::LfoTriggerMode::Free;
    p2.triggerOn = model::LfoTriggerOn::Both;
    fix->stage.setParams(2, 2, p2);

    // Track 3: bypassed; Track 4: kNoDest; Track 5: multi-target zero-depth.
    fix->stage.setParams(2, 3, makeSingleLfo(ParamId::PlaybackPitch, 100, false, true));
    fix->stage.setParams(2, 4, makeSingleLfo(engine::mod::kNoDest, 100, false, false));
    fix->stage.setParams(2, 5,
                         makeSlotsLfo({makeCatSlot(ParamId::PlaybackPitch, 0), makeCatSlot(engine::mod::kNoDest, 0),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)}));

    // Track 6: multi-target, Random, Retrigger on Both, free speed 50.
    auto p6 = makeSlotsLfo({makeCatSlot(ParamId::PlaybackPitch, 80), makeCatSlot(engine::mod::kNoDest, 0),
                            makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                           LfoShape::Random, 50.0f, 100, 0, false, false);
    p6.randomStart = 7;
    p6.mode = model::LfoTriggerMode::Retrigger;
    p6.triggerOn = model::LfoTriggerOn::Both;
    fix->stage.setParams(2, 6, p6);

    // Track 7: single-target, Sine, Retrigger on Pad, free speed 40.
    auto p7 = makeSingleLfo(ParamId::PlaybackPitch, 100, false, false);
    p7.shape = LfoShape::Sine;
    p7.speed = 40.0f;
    p7.mode = model::LfoTriggerMode::Retrigger;
    p7.triggerOn = model::LfoTriggerOn::Pad;
    fix->stage.setParams(2, 7, p7);

    // Rack 4 Track 0: unsupported sink target so bgAppliedMask_[4] stays 0, letting lock depth=0 clear rack bit.
    fix->stage.setParams(4, 0, makeSingleLfo(ParamId::TrackType, 100));

    // Block 1: invalid track, wrong rack, Hold locks on all 3 slots, Revert locks, null locks on clean track,
    // Pad/Step/Off trigger combinations, and startedThisBlock == true.
    std::array<float, model::kLockSlotCount> holdVals{};
    std::array<std::uint8_t, model::kLockSlotCount> holdChg{};
    holdVals[static_cast<std::size_t>(kSpd)] = 96.0f;
    holdVals[static_cast<std::size_t>(kDep)] = 80.0f;
    holdVals[static_cast<std::size_t>(kPhs)] = 32.0f;
    holdChg[static_cast<std::size_t>(kSpd)] = 1u;
    holdChg[static_cast<std::size_t>(kDep)] = 1u;
    holdChg[static_cast<std::size_t>(kPhs)] = 1u;
    const std::uint64_t allThreeMask =
        (std::uint64_t{1} << kSpd) | (std::uint64_t{1} << kDep) | (std::uint64_t{1} << kPhs);
    const engine::notes::LockSet holdLocks{allThreeMask, holdVals.data(), holdChg.data()};

    std::array<float, model::kLockSlotCount> depVals{};
    depVals[static_cast<std::size_t>(kDep)] = 90.0f;
    const engine::notes::LockSet depOnlyLocks{std::uint64_t{1} << kDep, depVals.data(), nullptr};

    std::array<float, model::kLockSlotCount> spdVals{};
    spdVals[static_cast<std::size_t>(kSpd)] = 80.0f;
    const engine::notes::LockSet spdOnlyLocks{std::uint64_t{1} << kSpd, spdVals.data(), nullptr};

    std::array<engine::notes::NoteEvent, 11> ev1{};
    ev1[0] = {
        2, 16, 100,  0,      engine::notes::NoteKind::On, engine::notes::NoteSource::Pad, 1, false, false, 60, 0, 0,
        0, 0,  0.0f, nullptr};
    ev1[1] = {0,
              0,
              100,
              0,
              engine::notes::NoteKind::On,
              engine::notes::NoteSource::Sequencer,
              2,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &holdLocks};
    ev1[2] = {2,
              0,
              100,
              0,
              engine::notes::NoteKind::On,
              engine::notes::NoteSource::Sequencer,
              3,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &holdLocks};
    ev1[3] = {
        2, 0, 100,  0,      engine::notes::NoteKind::On, engine::notes::NoteSource::Pad, 17, false, false, 60, 0, 0,
        0, 0, 0.0f, nullptr};
    ev1[4] = {2,
              1,
              100,
              0,
              engine::notes::NoteKind::Half,
              engine::notes::NoteSource::Sequencer,
              23,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &depOnlyLocks};
    ev1[5] = {
        2, 2, 100,  0,      engine::notes::NoteKind::On, engine::notes::NoteSource::Pad, 5, false, false, 60, 0, 0,
        0, 0, 0.0f, nullptr};
    ev1[6] = {2,
              2,
              100,
              0,
              engine::notes::NoteKind::On,
              engine::notes::NoteSource::Sequencer,
              6,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              nullptr};
    ev1[7] = {2,
              3,
              0,
              0,
              engine::notes::NoteKind::LockOnly,
              engine::notes::NoteSource::Sequencer,
              7,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &spdOnlyLocks};
    ev1[8] = {2,
              4,
              0,
              0,
              engine::notes::NoteKind::LockOnly,
              engine::notes::NoteSource::Sequencer,
              8,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &spdOnlyLocks};
    ev1[9] = {2,
              5,
              0,
              0,
              engine::notes::NoteKind::LockOnly,
              engine::notes::NoteSource::Sequencer,
              9,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &spdOnlyLocks};
    ev1[10] = {
        2, 6, 0,    0,      engine::notes::NoteKind::Off, engine::notes::NoteSource::Pad, 10, false, false, 60, 0, 0,
        0, 0, 0.0f, nullptr};

    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.0, 0.125, 120.0, true, true), 0, ev1, fix->fx, fix->sink);
    CHECK(std::fabs(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc)) > 1.0f);
    CHECK(std::fabs(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc)) > 1.0f);
    CHECK(std::fabs(fix->pool.slotVoice(slot2t2)->modCents(lfoSrc)) > 1.0f);
    CHECK(fix->pool.slotVoice(slot2t3)->modCents(lfoSrc) == 0.0f);
    CHECK(std::fabs(fix->pool.slotVoice(slot2t6)->modCents(lfoSrc)) > 0.0f);
    CHECK(fix->pool.slotVoice(slot2t7)->modCents(lfoSrc) == 0.0f); // Sine at phase 0 starts at 0.0f
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);

    // Block 2: follow-up step with null locks retains held locks on Track 0; lock depth=0 deactivates single-target
    // Track 1 and Rack 4 Track 0 (clearing bgActiveRacksMask_ inside the event loop); dirty Track 6 with unchanged
    // speed skips setSpeedHz; Track 7 advances off zero.
    p6.phase = 32;
    fix->stage.setParams(2, 6, p6);
    std::array<float, model::kLockSlotCount> zeroDepVals{};
    zeroDepVals[static_cast<std::size_t>(kDep)] = 0.0f;
    const engine::notes::LockSet zeroDepLocks{std::uint64_t{1} << kDep, zeroDepVals.data(), nullptr};

    std::array<engine::notes::NoteEvent, 3> ev2{};
    ev2[0] = {2,
              0,
              100,
              0,
              engine::notes::NoteKind::On,
              engine::notes::NoteSource::Sequencer,
              0,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              nullptr};
    ev2[1] = {2,
              1,
              0,
              0,
              engine::notes::NoteKind::LockOnly,
              engine::notes::NoteSource::Sequencer,
              0,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &zeroDepLocks};
    ev2[2] = {4,
              0,
              0,
              0,
              engine::notes::NoteKind::LockOnly,
              engine::notes::NoteSource::Sequencer,
              0,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &zeroDepLocks};
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.125, 0.25, 120.0, true, false), 0, ev2, fix->fx, fix->sink);
    CHECK(std::fabs(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc)) > 1.0f);
    CHECK(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc) == 0.0f);
    CHECK(std::fabs(fix->pool.slotVoice(slot2t7)->modCents(lfoSrc)) > 1.0f);
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);

    // Block 3: lock depth=0 deactivates multi-target Track 0; lock depth=100 reactivates single-target Track 1;
    // Track 2 bypassed releases cleanly.
    std::array<float, model::kLockSlotCount> fullDepVals{};
    fullDepVals[static_cast<std::size_t>(kDep)] = 100.0f;
    const engine::notes::LockSet fullDepLocks{std::uint64_t{1} << kDep, fullDepVals.data(), nullptr};
    fix->stage.setParams(2, 2, makeSingleLfo(ParamId::PlaybackPitch, 100, false, true));
    std::array<engine::notes::NoteEvent, 2> ev3{};
    ev3[0] = {2,
              0,
              0,
              0,
              engine::notes::NoteKind::LockOnly,
              engine::notes::NoteSource::Sequencer,
              0,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &zeroDepLocks};
    ev3[1] = {2,
              1,
              100,
              0,
              engine::notes::NoteKind::On,
              engine::notes::NoteSource::Sequencer,
              0,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &fullDepLocks};
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.25, 0.375, 120.0, true, false), 0, ev3, fix->fx, fix->sink);
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) == 0.0f);
    CHECK(std::fabs(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc)) > 1.0f);
    CHECK(fix->pool.slotVoice(slot2t2)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);

    // Block 4: multi-target lockScale with locked depth=64 and negative slot.depth=-50 on Square phase=0 (+1.0f).
    auto pNeg = makeSlotsLfo({makeCatSlot(ParamId::PlaybackPitch, -50), makeCatSlot(engine::mod::kNoDest, 0),
                              makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                             LfoShape::Square, 0.0f, 100, 0, false, false);
    fix->stage.setParams(2, 0, pNeg);
    std::array<float, model::kLockSlotCount> halfDepVals{};
    halfDepVals[static_cast<std::size_t>(kDep)] = 64.0f;
    const engine::notes::LockSet halfDepLocks{std::uint64_t{1} << kDep, halfDepVals.data(), nullptr};
    std::array<engine::notes::NoteEvent, 1> ev4{};
    ev4[0] = {2,
              0,
              100,
              0,
              engine::notes::NoteKind::On,
              engine::notes::NoteSource::Sequencer,
              0,
              false,
              false,
              60,
              0,
              0,
              0,
              0,
              0.0f,
              &halfDepLocks};
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.375, 0.5, 120.0, true, true), 0, ev4, fix->fx, fix->sink);
    const float expectedCents = -0.5f * model::lfo::depth01(64.0f) * engine::mod::kPitchSpanCents;
    CHECK(fix->pool.slotVoice(slot2t0)->modCents(lfoSrc) == Catch::Approx(expectedCents).margin(1.0f));
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
}

TEST_CASE("b7a.lfo_bg.targets_summing_release_all_fx_scopes_and_clap_edges: sum, skip, release & CLAP lifecycle",
          "[b7a][engine][lfo][parity]")
{
    auto fix = std::make_unique<BgLfoFixture>();
    const int utilIns = findTypeIndex(fix->fx, ::fx::SlotKind::Insert, "utility");
    const int utilSend = findTypeIndex(fix->fx, ::fx::SlotKind::Send, "utility");
    REQUIRE(utilIns >= 0);
    REQUIRE(utilSend >= 0);

    REQUIRE(fix->fx.allocateTrackChain(0, 0) >= 0);
    REQUIRE(fix->fx.allocateTrackChain(2, 0) >= 0);
    REQUIRE(fix->fx.allocateTrackChain(2, 11) >= 0);
    setUtilityUnityTrack(fix->fx, 0, 0, 0, utilIns);
    setUtilityUnityTrack(fix->fx, 2, 0, 0, utilIns);
    setUtilityUnityTrack(fix->fx, 2, 11, 0, utilIns);
    setUtilityUnitySlot(fix->fx, rackSlot(0, 0), utilIns);
    setUtilityUnitySlot(fix->fx, rackSlot(2, 0), utilIns);
    setUtilityUnitySlot(fix->fx, sendASlot(0), utilSend);
    setUtilityUnitySlot(fix->fx, sendBSlot(0), utilSend);
    warmUtilityScopes(fix->fx);

    const int slot0t6 = fix->triggerVoice(0, 6);
    const int slot2t1 = fix->triggerVoice(2, 1);
    const int slot2t6 = fix->triggerVoice(2, 6);
    const int slot2t7 = fix->triggerVoice(2, 7);
    const int slot2t8 = fix->triggerVoice(2, 8);
    REQUIRE(slot0t6 >= 0);
    REQUIRE(slot2t1 >= 0);
    REQUIRE(slot2t6 >= 0);
    REQUIRE(slot2t7 >= 0);
    REQUIRE(slot2t8 >= 0);
    const int lfoSrc = static_cast<int>(engine::voice::ModSource::Lfo);

    // Track 0 sums two Fx1P1 slots (+12 each = +24) while skipping SeqStepProb & SeqStepMute.
    fix->stage.setParams(2, 0,
                         makeSlotsLfo({makeCatSlot(ParamId::Fx1P1, 12), makeCatSlot(ParamId::Fx1P1, 12),
                                       makeCatSlot(ParamId::SeqStepProb, 80), makeCatSlot(ParamId::SeqStepMute, 80)}));
    // Track 11 single Fx1P1 (+12) reference proves Track 0 actually summed both slots.
    fix->stage.setParams(2, 11,
                         makeSlotsLfo({makeCatSlot(ParamId::Fx1P1, 12), makeCatSlot(engine::mod::kNoDest, 0),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)}));
    // Track 1 applies RackFx1P1, SendAFx1P1, SendBFx1P1, and negative PlaybackPitch (-50).
    fix->stage.setParams(
        2, 1,
        makeSlotsLfo({makeCatSlot(ParamId::RackFx1P1, 20), makeCatSlot(ParamId::SendAFx1P1, 20),
                      makeCatSlot(ParamId::SendBFx1P1, 20), makeCatSlot(ParamId::PlaybackPitch, -50)}));
    // Track 2 targets unleased Track FX + empty unit-1 slots on Rack/SendA/SendB (appliedType == -1).
    fix->stage.setParams(2, 2,
                         makeSlotsLfo({makeCatSlot(ParamId::Fx1P1, 50), makeCatSlot(ParamId::RackFx2P1, 50),
                                       makeCatSlot(ParamId::SendAFx2P1, 50), makeCatSlot(ParamId::SendBFx2P1, 50)}));
    // Track 3 skips inactive, zero-depth, and unsupported sink target (sink.modulateRack returns false).
    fix->stage.setParams(2, 3,
                         makeSlotsLfo({makeCatSlot(engine::mod::kNoDest, 50), makeCatSlot(ParamId::PlaybackPitch, 0),
                                       makeCatSlot(ParamId::TrackType, 80), makeCatSlot(engine::mod::kNoDest, 0)}));
    // Tracks 4 & 5: single-target SeqStepProb / SeqStepMute skipped in background racks.
    fix->stage.setParams(2, 4, makeSingleLfo(ParamId::SeqStepProb, 100));
    fix->stage.setParams(2, 5, makeSingleLfo(ParamId::SeqStepMute, 100));
    // Track 6: single-target PlaybackPitch applied.
    fix->stage.setParams(2, 6, makeSingleLfo(ParamId::PlaybackPitch, 100));
    // Tracks 7..10: all 6 amp-env targets, all 4 strip mixer targets, all 4 rack bus targets.
    fix->stage.setParams(2, 7,
                         makeSlotsLfo({makeCatSlot(ParamId::EnvVelocity, 40), makeCatSlot(ParamId::EnvAttack, 40),
                                       makeCatSlot(ParamId::EnvHold, 40), makeCatSlot(ParamId::EnvDecay, 40)}));
    fix->stage.setParams(2, 8,
                         makeSlotsLfo({makeCatSlot(ParamId::EnvSustain, 40), makeCatSlot(ParamId::EnvRelease, 40),
                                       makeCatSlot(ParamId::TrackVolume, 40), makeCatSlot(ParamId::TrackPan, 40)}));
    fix->stage.setParams(2, 9,
                         makeSlotsLfo({makeCatSlot(ParamId::SendAmount, 40), makeCatSlot(ParamId::SendAmountB, 40),
                                       makeCatSlot(ParamId::RackVolume, 40), makeCatSlot(ParamId::RackPan, 40)}));
    fix->stage.setParams(2, 10,
                         makeSlotsLfo({makeCatSlot(ParamId::RackSendA, 40), makeCatSlot(ParamId::RackSendB, 40),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)}));

    // Block 1: apply all catalogue targets.
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.0, 0.125, 120.0, true, true), 0, {}, fix->fx, fix->sink);
    const float sumOut = measureTrackDc(fix->fx, 2, 0);
    const float singleOut = measureTrackDc(fix->fx, 2, 11);
    CHECK(singleOut > 0.55f);
    CHECK(sumOut > singleOut + 0.05f);
    CHECK(measureRackDc(fix->fx, 2) > 0.6f);
    CHECK(measureSendDc(fix->fx, 0) > 0.6f);
    CHECK(measureSendDc(fix->fx, 1) > 0.6f);
    CHECK(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc) < -100.0f);
    CHECK(fix->pool.slotVoice(slot2t6)->modCents(lfoSrc) > 100.0f);
    CHECK(fix->pool.envelopes().modulated(slot2t7, engine::mod::AmpEnvField::Velocity, 64) != 64);
    CHECK(fix->pool.envelopes().modulated(slot2t7, engine::mod::AmpEnvField::Attack, 40) != 40);
    CHECK(fix->pool.envelopes().modulated(slot2t7, engine::mod::AmpEnvField::Hold, 60) != 60);
    CHECK(fix->pool.envelopes().modulated(slot2t7, engine::mod::AmpEnvField::Decay, 40) != 40);
    CHECK(fix->pool.envelopes().modulated(slot2t8, engine::mod::AmpEnvField::Sustain, 64) != 64);
    CHECK(fix->pool.envelopes().modulated(slot2t8, engine::mod::AmpEnvField::Release, 40) != 40);
    CHECK(fix->mixer.applied(2, 8).volume != fix->baseStrip.volume);
    CHECK(fix->mixer.applied(2, 8).pan != fix->baseStrip.pan);
    CHECK(fix->mixer.applied(2, 9).send != fix->baseStrip.send);
    CHECK(fix->mixer.applied(2, 9).sendB != fix->baseStrip.sendB);
    const auto bus2 = fix->mixer.appliedRackBus(2);
    CHECK(bus2.volume != fix->baseBus.volume);
    CHECK(bus2.pan != fix->baseBus.pan);
    CHECK(bus2.send != fix->baseBus.send);
    CHECK(bus2.sendB != fix->baseBus.sendB);

    // Rack 0 remains 100% untouched.
    CHECK(measureTrackDc(fix->fx, 0, 0) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(measureRackDc(fix->fx, 0) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(fix->pool.slotVoice(slot0t6)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->mixer.applied(0, 8).volume == fix->baseStrip.volume);
    CHECK(fix->mixer.appliedRackBus(0).volume == fix->baseBus.volume);

    // Block 2: drop dup slot 1 on Track 0 (hits dupPrev + stillUsed); bypass Tracks 1 & 2 (releases FX + empty FX +
    // sink); zero depth on Track 6 (releases single-target).
    fix->stage.setParams(2, 0,
                         makeSlotsLfo({makeCatSlot(ParamId::Fx1P1, 12), makeCatSlot(engine::mod::kNoDest, 0),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)}));
    fix->stage.setParams(2, 1, makeSingleLfo(ParamId::PlaybackPitch, 100, false, true));
    fix->stage.setParams(2, 2, makeSingleLfo(ParamId::PlaybackPitch, 100, false, true));
    fix->stage.setParams(2, 6, makeSingleLfo(ParamId::PlaybackPitch, 0));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.125, 0.25, 120.0, true, false), 0, {}, fix->fx, fix->sink);
    CHECK(measureTrackDc(fix->fx, 2, 0) > 0.55f);
    CHECK(measureRackDc(fix->fx, 2) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(measureSendDc(fix->fx, 0) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(measureSendDc(fix->fx, 1) == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(fix->pool.slotVoice(slot2t1)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->pool.slotVoice(slot2t6)->modCents(lfoSrc) == 0.0f);

    // Block 3: bypass Track 0 -> releases Track FX back to baseline.
    fix->stage.setParams(2, 0, makeSingleLfo(ParamId::PlaybackPitch, 100, false, true));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.25, 0.375, 120.0, true, false), 0, {}, fix->fx, fix->sink);
    CHECK(measureTrackDc(fix->fx, 2, 0) == Catch::Approx(0.5f).margin(1e-4f));

    // Sub-test B: CLAP targets on Rack 2 Track 12 (Square speed=0 stays exact +1.0f across consecutive blocks).
    PlugModCapture cap;
    fix->stage.setParams(2, 12,
                         makeSlotsLfo({makeClapSlot(LfoTargetKind::ClapFx, 0, 101u, 80),
                                       makeClapSlot(LfoTargetKind::ClapTrack, 0, 202u, 80),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                                      LfoShape::Square, 0.0f, 100, 0, false, false));

    // Step 1: initial push.
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.375, 0.5, 120.0, true, true), 0, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    REQUIRE(cap.fxCount == 1u);
    CHECK(cap.fxEvents[0].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.fxEvents[0].ev.value01 == Catch::Approx(0.9f).margin(1e-4f));
    REQUIRE(cap.trackCount == 1u);
    CHECK(cap.trackEvents[0].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.trackEvents[0].ev.value01 == Catch::Approx(0.9f).margin(1e-4f));

    // Step 2: identical lastVal -> zero redundant pushes.
    cap.clear();
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.5, 0.625, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    CHECK(cap.fxCount == 0u);
    CHECK(cap.trackCount == 0u);

    // Step 3: phase=64 flips Square to -1.0f -> value01 updates to 0.1f.
    fix->stage.setParams(2, 12,
                         makeSlotsLfo({makeClapSlot(LfoTargetKind::ClapFx, 0, 101u, 80),
                                       makeClapSlot(LfoTargetKind::ClapTrack, 0, 202u, 80),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                                      LfoShape::Square, 0.0f, 100, 64, false, false));
    cap.clear();
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.625, 0.75, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    REQUIRE(cap.fxCount == 1u);
    CHECK(cap.fxEvents[0].ev.value01 == Catch::Approx(0.1f).margin(1e-4f));
    REQUIRE(cap.trackCount == 1u);
    CHECK(cap.trackEvents[0].ev.value01 == Catch::Approx(0.1f).margin(1e-4f));

    // Step 4: change fxUnit (0 -> 1) and clapParamId (202 -> 203) -> release old + activate new.
    fix->stage.setParams(2, 12,
                         makeSlotsLfo({makeClapSlot(LfoTargetKind::ClapFx, 1, 101u, 80),
                                       makeClapSlot(LfoTargetKind::ClapTrack, 0, 203u, 80),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                                      LfoShape::Square, 0.0f, 100, 64, false, false));
    cap.clear();
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.75, 0.875, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    REQUIRE(cap.fxCount == 2u);
    CHECK(cap.fxEvents[0].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.fxEvents[0].fxSlot == engine::fxbank::insertSlot(12, 0));
    CHECK(cap.fxEvents[1].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.fxEvents[1].fxSlot == engine::fxbank::insertSlot(12, 1));
    REQUIRE(cap.trackCount == 2u);
    CHECK(cap.trackEvents[0].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.trackEvents[0].ev.clapId == 202u);
    CHECK(cap.trackEvents[1].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.trackEvents[1].ev.clapId == 203u);

    // Step 5: swap kinds across slots (ClapFx <-> ClapTrack) -> release old kind + activate new kind.
    fix->stage.setParams(2, 12,
                         makeSlotsLfo({makeClapSlot(LfoTargetKind::ClapTrack, 0, 300u, 80),
                                       makeClapSlot(LfoTargetKind::ClapFx, 2, 301u, 80),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                                      LfoShape::Square, 0.0f, 100, 64, false, false));
    cap.clear();
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(0.875, 1.0, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    REQUIRE(cap.fxCount == 2u);
    CHECK(cap.fxEvents[0].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.fxEvents[0].ev.clapId == 101u);
    CHECK(cap.fxEvents[1].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.fxEvents[1].ev.clapId == 301u);
    CHECK(cap.fxEvents[1].fxSlot == engine::fxbank::insertSlot(12, 2));
    REQUIRE(cap.trackCount == 2u);
    // Slot 0 switches ClapFx(101)->ClapTrack(300) before slot 1 switches ClapTrack(203)->ClapFx(301).
    CHECK(cap.trackEvents[0].ev.flags == engine::mod::kStripModActive);
    CHECK(cap.trackEvents[0].ev.clapId == 300u);
    CHECK(cap.trackEvents[1].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.trackEvents[1].ev.clapId == 203u);

    // Step 6: deactivate with valid callbacks -> clean single-shot release.
    fix->stage.setParams(2, 12, makeSingleLfo(ParamId::PlaybackPitch, 100, false, true));
    cap.clear();
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(1.0, 1.125, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      &PlugModCapture::pushTrack, &PlugModCapture::pushFx, &cap);
    REQUIRE(cap.fxCount == 1u);
    CHECK(cap.fxEvents[0].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.fxEvents[0].ev.clapId == 301u);
    REQUIRE(cap.trackCount == 1u);
    CHECK(cap.trackEvents[0].ev.flags == engine::mod::kStripModRelease);
    CHECK(cap.trackEvents[0].ev.clapId == 300u);

    // Step 7: apply + deactivate with nullptr callbacks covers null-callback branches in CLAP apply/release.
    fix->stage.setParams(2, 12,
                         makeSlotsLfo({makeClapSlot(LfoTargetKind::ClapFx, 0, 501u, 80),
                                       makeClapSlot(LfoTargetKind::ClapTrack, 0, 502u, 80),
                                       makeCatSlot(engine::mod::kNoDest, 0), makeCatSlot(engine::mod::kNoDest, 0)},
                                      LfoShape::Square, 0.0f, 100, 0, false, false));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(1.125, 1.25, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      nullptr, nullptr, nullptr);
    fix->stage.setParams(2, 12, makeSingleLfo(ParamId::PlaybackPitch, 100, false, true));
    fix->stage.processBackgroundRacks(makeLfoBlockCtx(1.25, 1.375, 120.0, true, false), 0, {}, fix->fx, fix->sink,
                                      nullptr, nullptr, nullptr);

    // Rack 0 stays untouched throughout.
    CHECK(fix->pool.slotVoice(slot0t6)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->mixer.appliedRackBus(0).volume == fix->baseBus.volume);
}

TEST_CASE("b7a.lfo_bg.track_mod_sink_explicit_and_legacy_paths: null, no-pool, env, pitch, rack/send/strip & legacy",
          "[b7a][engine][lfo][parity]")
{
    const engine::mod::ModValue offVal{0.2f, 0.0f, false};
    const engine::mod::ModValue ovrVal{0.0f, 0.75f, true};

    // Default-constructed sink (sources_ == nullptr).
    TrackModSink nullSink;
    CHECK_FALSE(nullSink.modulate(0, ParamId::PlaybackPitch, offVal));
    CHECK_FALSE(nullSink.modulateRack(2, 0, ParamId::PlaybackPitch, offVal));
    nullSink.release(0, ParamId::PlaybackPitch);
    nullSink.releaseRack(2, 0, ParamId::PlaybackPitch);

    // Standalone SourceBank with voicePool() == nullptr and mixer_ == nullptr.
    {
        engine::sources::SourceBank noPoolSources;
        noPoolSources.prepare(44100.0, kN);
        TrackModSink noPoolSink;
        noPoolSink.attach(&noPoolSources, nullptr);
        CHECK_FALSE(noPoolSink.modulateRack(2, -1, ParamId::PlaybackPitch, offVal));
        CHECK_FALSE(noPoolSink.modulateRack(2, base::kTracks, ParamId::PlaybackPitch, offVal));
        noPoolSink.releaseRack(2, -1, ParamId::PlaybackPitch);
        CHECK(noPoolSink.modulateRack(0, 0, ParamId::PlaybackPitch, offVal));
        CHECK(noPoolSink.modulateRack(0, 0, ParamId::PlaybackPitch, ovrVal));
        noPoolSink.releaseRack(0, 0, ParamId::PlaybackPitch);
        CHECK(noPoolSink.modulateRack(2, 0, ParamId::SeqStepProb, offVal));
        CHECK(noPoolSink.modulateRack(2, 0, ParamId::SeqStepMute, offVal));
        CHECK_FALSE(noPoolSink.modulateRack(2, 0, ParamId::RackVolume, offVal));
    }

    // Full TrackModSink attached to real GlobalVoicePool + SourceBank + Mixer.
    auto fix = std::make_unique<BgLfoFixture>();
    const int slot0 = fix->triggerVoice(0, 0);
    const int slot2 = fix->triggerVoice(2, 0);
    REQUIRE(slot0 >= 0);
    REQUIRE(slot2 >= 0);
    const int lfoSrc = static_cast<int>(engine::voice::ModSource::Lfo);

    // PlaybackPitch with voicePool() != nullptr (offset, override, release) on Rack 2; Rack 0 untouched.
    CHECK(fix->sink.modulateRack(2, 0, ParamId::PlaybackPitch, offVal));
    CHECK(fix->pool.slotVoice(slot2)->modCents(lfoSrc) == Catch::Approx(0.2f * engine::mod::kPitchSpanCents));
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
    CHECK(fix->sink.modulateRack(2, 0, ParamId::PlaybackPitch, ovrVal));
    CHECK(fix->pool.slotVoice(slot2)->modCents(lfoSrc) == Catch::Approx(0.25f * engine::mod::kPitchSpanCents));
    CHECK(fix->pool.slotVoice(slot0)->modCents(lfoSrc) == 0.0f);
    fix->sink.releaseRack(2, 0, ParamId::PlaybackPitch);
    CHECK(fix->pool.slotVoice(slot2)->modCents(lfoSrc) == 0.0f);

    // All 6 AmpEnv targets on Rack 2; Rack 0 untouched.
    struct EnvCase
    {
        ParamId id;
        engine::mod::AmpEnvField field;
        int base;
    };
    const std::array<EnvCase, 6> envCases{{
        {ParamId::EnvVelocity, engine::mod::AmpEnvField::Velocity, 64},
        {ParamId::EnvAttack, engine::mod::AmpEnvField::Attack, 40},
        {ParamId::EnvHold, engine::mod::AmpEnvField::Hold, 60},
        {ParamId::EnvRelease, engine::mod::AmpEnvField::Release, 40},
        {ParamId::EnvDecay, engine::mod::AmpEnvField::Decay, 40},
        {ParamId::EnvSustain, engine::mod::AmpEnvField::Sustain, 64},
    }};
    for (const auto& ec : envCases)
    {
        const int base0 = fix->pool.envelopes().modulated(slot0, ec.field, ec.base);
        const int base2 = fix->pool.envelopes().modulated(slot2, ec.field, ec.base);
        CHECK(fix->sink.modulateRack(2, 0, ec.id, offVal));
        CHECK(fix->pool.envelopes().modulated(slot2, ec.field, ec.base) != base2);
        CHECK(fix->pool.envelopes().modulated(slot0, ec.field, ec.base) == base0);
        fix->sink.releaseRack(2, 0, ec.id);
        CHECK(fix->pool.envelopes().modulated(slot2, ec.field, ec.base) == base2);
    }

    // All 4 Rack Bus targets: explicit rack >= 0 (offset, override, release) and legacy rack < 0 focus migration.
    const std::array<ParamId, 4> rackIds{ParamId::RackVolume, ParamId::RackPan, ParamId::RackSendA, ParamId::RackSendB};
    for (const ParamId id : rackIds)
    {
        // Explicit rack = 2.
        CHECK(fix->sink.modulateRack(2, 0, id, offVal));
        const auto mOff = fix->mixer.appliedRackBus(2);
        const auto mR0 = fix->mixer.appliedRackBus(0);
        CHECK(mR0 == fix->baseBus);
        CHECK(fix->sink.modulateRack(2, 0, id, ovrVal));
        const auto mOvr = fix->mixer.appliedRackBus(2);
        CHECK(fix->mixer.appliedRackBus(0) == fix->baseBus);
        if (id == ParamId::RackVolume)
        {
            CHECK(mOff.volume != fix->baseBus.volume);
            CHECK(mOvr.volume != mOff.volume);
        }
        else if (id == ParamId::RackPan)
        {
            CHECK(mOff.pan != fix->baseBus.pan);
            CHECK(mOvr.pan != mOff.pan);
        }
        else if (id == ParamId::RackSendA)
        {
            CHECK(mOff.send != fix->baseBus.send);
            CHECK(mOvr.send != mOff.send);
        }
        else
        {
            CHECK(mOff.sendB != fix->baseBus.sendB);
            CHECK(mOvr.sendB != mOff.sendB);
        }
        fix->sink.releaseRack(2, 0, id);
        CHECK(fix->mixer.appliedRackBus(2) == fix->baseBus);

        // Legacy rack = -1 follows sources_->focusedRack() and clears previous rack on focus change.
        fix->sources.setFocusedRack(0);
        CHECK(fix->sink.modulate(0, id, offVal));
        CHECK(fix->mixer.appliedRackBus(0) != fix->baseBus);
        fix->sources.setFocusedRack(1);
        CHECK(fix->sink.modulate(0, id, ovrVal));
        CHECK(fix->mixer.appliedRackBus(0) == fix->baseBus);
        CHECK(fix->mixer.appliedRackBus(1) != fix->baseBus);
        fix->sink.release(0, id); // clears lastRackModRack_[wi] (1) and resets to -1
        CHECK(fix->mixer.appliedRackBus(1) == fix->baseBus);
        fix->sink.release(0, id); // lastRackModRack_[wi] == -1 -> clears curRack (1) safely
        CHECK(fix->mixer.appliedRackBus(1) == fix->baseBus);
    }
    fix->sources.setFocusedRack(0);

    // ProjectSendVolume & ProjectSendBVolume (offset, override, release).
    for (int bus = 0; bus < 2; ++bus)
    {
        const ParamId id = bus == 0 ? ParamId::ProjectSendVolume : ParamId::ProjectSendBVolume;
        const int baseRet = fix->mixer.appliedSendReturn(bus);
        CHECK(fix->sink.modulateRack(2, 0, id, offVal));
        const int offRet = fix->mixer.appliedSendReturn(bus);
        CHECK(offRet != baseRet);
        CHECK(fix->sink.modulateRack(2, 0, id, ovrVal));
        CHECK(fix->mixer.appliedSendReturn(bus) != offRet);
        fix->sink.releaseRack(2, 0, id);
        CHECK(fix->mixer.appliedSendReturn(bus) == baseRet);
    }

    // All 4 Track Mixer targets (offset, override, release) on Rack 2; Rack 0 untouched.
    const std::array<ParamId, 4> stripIds{ParamId::TrackVolume, ParamId::TrackPan, ParamId::SendAmount,
                                          ParamId::SendAmountB};
    for (const ParamId id : stripIds)
    {
        CHECK(fix->sink.modulateRack(2, 0, id, offVal));
        const auto sOff = fix->mixer.applied(2, 0);
        CHECK(fix->mixer.applied(0, 0) == fix->baseStrip);
        CHECK(fix->sink.modulateRack(2, 0, id, ovrVal));
        const auto sOvr = fix->mixer.applied(2, 0);
        CHECK(fix->mixer.applied(0, 0) == fix->baseStrip);
        if (id == ParamId::TrackVolume)
        {
            CHECK(sOff.volume != fix->baseStrip.volume);
            CHECK(sOvr.volume != sOff.volume);
        }
        else if (id == ParamId::TrackPan)
        {
            CHECK(sOff.pan != fix->baseStrip.pan);
            CHECK(sOvr.pan != sOff.pan);
        }
        else if (id == ParamId::SendAmount)
        {
            CHECK(sOff.send != fix->baseStrip.send);
            CHECK(sOvr.send != sOff.send);
        }
        else
        {
            CHECK(sOff.sendB != fix->baseStrip.sendB);
            CHECK(sOvr.sendB != sOff.sendB);
        }
        fix->sink.releaseRack(2, 0, id);
        CHECK(fix->mixer.applied(2, 0) == fix->baseStrip);
    }

    // Unsupported ParamId returns false cleanly.
    CHECK_FALSE(fix->sink.modulateRack(2, 0, ParamId::TrackType, offVal));
}
