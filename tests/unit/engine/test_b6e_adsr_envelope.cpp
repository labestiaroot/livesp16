// PR-B6E Pass 2 Forensic Engine Suite (app::engine — tests_engine):
//   - AmpEnvelopeParams bijection (kAmpEnvModSlots == 6, Decay=4, Sustain=5), ampEnvFieldOf, defaults, clampIndex.
//   - Bit-exact AHR bypass when effDecay == 0 && effSustain == 127 (including hold=INF, hold=0, curves, gates, mod).
//   - ADSR / AHDSR transitions: Attack->Decay (hold=INF or hold=0), Attack->Hold->Decay->Sustain (finite hold),
//     hold < attack cut-short, Decay/Sustain release from all 4 active stages, noteId mismatch, AllOff, One-Shot,
//     RELEASE=INF holding sustainLevel_, sustain=0 exact 0.0f -> Idle.
//   - Decay table reuse (decay == release, 32-frame de-click floor, idx=1 -> 276, idx=127 -> framesOf(8.125)),
//     linear & geometric (kReleaseResidual=1e-4) decay curves, exact snap, scalar vs vector parity under FTZ.
//   - Live bypassChanged during Decay, Sustain, and finite Hold before holdEnd_.
//   - SceneImage clamping + injective 16x16 propagation through Engine::installScene / envelope / voicePool.
//   - TrackModSink + LfoStage + ModMatrix -> SourceBank + GlobalVoicePool active/background rack isolation,
//     trigger() applyTrackEnvModToSlot, release(), and modulated() [0, 127] clamping.
#include "AmpEnvHarness.h"
#include "NoteRig.h"

#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/mod/AmpEnvelope.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/mod/AmpEnvelopeParams.h"
#include "engine/mod/AmpEnvelopeTables.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/scene/SceneImage.h"
#include "engine/voice/GlobalVoicePool.h"
#include "model/EnvTime.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using namespace ampenv_test;
using engine::mod::AmpEnvelope;
using engine::mod::AmpEnvelopeBank;
using engine::mod::AmpEnvField;
using engine::mod::AmpEnvParams;
using engine::mod::AmpEnvStage;
using engine::mod::AmpEnvTables;
using engine::mod::EnvCurve;
using engine::mod::LfoParams;
using engine::mod::ModKind;
using engine::mod::ModSource;
using engine::mod::ModValue;
using engine::mod::TrackModSink;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using model::ampenv::EnvStage;
using params::ParamId;

namespace
{
AmpEnvParams adsrParams(int attack, int hold, int decay, int sustain, int release, bool curveA = false,
                        bool curveR = false)
{
    AmpEnvParams p = envParams(attack, hold, release, curveA, curveR);
    p.decay = static_cast<std::uint8_t>(decay);
    p.sustain = static_cast<std::uint8_t>(sustain);
    return p;
}

AmpEnvelope makeEnv(const AmpEnvParams& p, double bpm = 120.0)
{
    AmpEnvelope e;
    e.prepare(kRate);
    e.setParams(p, bpm);
    return e;
}

std::vector<float> renderTrace(AmpEnvelope& e, int blocks)
{
    std::vector<float> out;
    out.reserve(static_cast<std::size_t>(blocks * kBlock));
    render(e, out, blocks);
    return out;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
            return false;
    return true;
}

NoteEvent noteOff(int frame, std::int32_t noteId, int track = 0)
{
    NoteEvent e{};
    e.track = static_cast<std::uint8_t>(track);
    e.kind = NoteKind::Off;
    e.source = NoteSource::Pad;
    e.frame = static_cast<std::uint8_t>(frame);
    e.noteId = noteId;
    return e;
}

NoteEvent allOff(int frame, int track = 0)
{
    NoteEvent e{};
    e.track = static_cast<std::uint8_t>(track);
    e.kind = NoteKind::AllOff;
    e.source = NoteSource::Pad;
    e.frame = static_cast<std::uint8_t>(frame);
    e.noteId = engine::notes::kNoNote;
    return e;
}

void pushUniqueStage(std::vector<AmpEnvStage>& stages, AmpEnvStage s)
{
    if (stages.empty() || stages.back() != s)
        stages.push_back(s);
}

bool containsStage(const std::vector<AmpEnvStage>& stages, AmpEnvStage target)
{
    return std::find(stages.begin(), stages.end(), target) != stages.end();
}
} // namespace

TEST_CASE("b6e engine: AmpEnvelopeParams bijection, defaults, fields and clampIndex", "[b6e][engine][ampenv]")
{
    using namespace engine::mod;
    static_assert(kAmpEnvModSlots == 6);
    CHECK(kAmpEnvModSlots == 6);

    const std::array<std::pair<AmpEnvField, int>, 6> mapped{{
        {AmpEnvField::Velocity, 0},
        {AmpEnvField::Attack, 1},
        {AmpEnvField::Hold, 2},
        {AmpEnvField::Release, 3},
        {AmpEnvField::Decay, 4},
        {AmpEnvField::Sustain, 5},
    }};
    for (const auto& [field, slot] : mapped)
    {
        CHECK(ampEnvModSlot(field) == slot);
        CHECK(ampEnvFieldFromModSlot(slot) == field);
    }

    const std::array<AmpEnvField, 7> unmapped{{
        AmpEnvField::Sync,
        AmpEnvField::AttackCurve,
        AmpEnvField::ReleaseCurve,
        AmpEnvField::Retrigger,
        AmpEnvField::Bypass,
        AmpEnvField::VelocitySensitive,
        AmpEnvField::Count,
    }};
    for (const auto field : unmapped)
        CHECK(ampEnvModSlot(field) == -1);

    for (const int badSlot : {-1, -100, 6, 7, 99})
        CHECK(ampEnvFieldFromModSlot(badSlot) == AmpEnvField::Count);

    CHECK(ampEnvFieldOf(ParamId::EnvDecay) == AmpEnvField::Decay);
    CHECK(ampEnvFieldOf(ParamId::EnvSustain) == AmpEnvField::Sustain);
    CHECK(params::spec(ParamId::EnvDecay).defaultValue == Catch::Approx(0.0));
    CHECK(params::spec(ParamId::EnvSustain).defaultValue == Catch::Approx(127.0));

    const AmpEnvParams defaults{};
    CHECK(defaults.decay == 0);
    CHECK(defaults.sustain == 127);

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, nanVal) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, -infVal) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, -1.0f) == 0);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, infVal) == 127);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, 200.0f) == 127);
    CHECK(model::ampenv::clampIndex(EnvStage::Attack, 63.6f) == 64);

    AmpEnvParams p{};
    CHECK_FALSE(applyParam(p, AmpEnvField::Decay, 0.0f));
    CHECK_FALSE(applyParam(p, AmpEnvField::Sustain, 127.0f));
    CHECK(applyParam(p, AmpEnvField::Decay, 63.6f));
    CHECK(p.decay == 64);
    CHECK(applyParam(p, AmpEnvField::Decay, infVal));
    CHECK(p.decay == 127);
    CHECK(applyParam(p, AmpEnvField::Decay, -infVal));
    CHECK(p.decay == 0);
    CHECK(applyParam(p, AmpEnvField::Decay, 40.0f));
    CHECK(p.decay == 40);
    CHECK(applyParam(p, AmpEnvField::Decay, nanVal));
    CHECK(p.decay == 0);

    CHECK(applyParam(p, AmpEnvField::Sustain, 63.6f));
    CHECK(p.sustain == 64);
    CHECK(applyParam(p, AmpEnvField::Sustain, -infVal));
    CHECK(p.sustain == 0);
    CHECK(applyParam(p, AmpEnvField::Sustain, infVal));
    CHECK(p.sustain == 127);
    CHECK(applyParam(p, AmpEnvField::Sustain, 55.0f));
    CHECK(p.sustain == 55);
    CHECK(applyParam(p, AmpEnvField::Sustain, nanVal));
    CHECK(p.sustain == 0);
}

TEST_CASE("b6e engine: decay=0 sustain=127 skips Decay/Sustain bit-exact vs AHR", "[b6e][engine][ampenv]")
{
    base::os::ScopedDenormalsOff ftz;
    AmpEnvTables tables;
    tables.prepare(kRate);
    const float peak = AmpEnvTables::velocityLevel(127);

    for (const int a : {0, 20})
        for (const int h : {0, 20, 128})
            for (const int r : {0, 20, 128})
                for (const bool gate : {false, true})
                    for (const bool curve : {false, true})
                    {
                        CAPTURE(a, h, r, gate, curve);
                        const AmpEnvParams p = adsrParams(a, h, 0, 127, r, curve, curve);
                        AmpEnvelope envVec = makeEnv(p);
                        AmpEnvelope envScal = makeEnv(p);
                        envVec.useScalarKernels(false);
                        envScal.useScalarKernels(true);

                        envVec.trigger(hit(0), gate);
                        envScal.trigger(hit(0), gate);

                        std::vector<float> traceVec;
                        std::vector<float> traceScal;
                        std::vector<AmpEnvStage> stages;
                        alignas(16) float gV[kBlock];
                        alignas(16) float gS[kBlock];

                        const int atkFrames = tables.attack(static_cast<std::uint8_t>(a), false).frames;
                        const int holdFrames = tables.hold(static_cast<std::uint8_t>(h), false);
                        const int relBlock = (h == 128) ? 200 : 220;

                        for (int b = 0; b < 320; ++b)
                        {
                            if (gate && b == relBlock)
                            {
                                envVec.trigger(noteOff(0, 1), false);
                                envScal.trigger(noteOff(0, 1), false);
                            }
                            envVec.renderGain(gV);
                            envScal.renderGain(gS);
                            for (int i = 0; i < kBlock; ++i)
                            {
                                traceVec.push_back(gV[i]);
                                traceScal.push_back(gS[i]);
                            }
                            pushUniqueStage(stages, envVec.stage());
                        }

                        CHECK(sameBits(traceVec, traceScal));
                        CHECK_FALSE(containsStage(stages, AmpEnvStage::Decay));
                        CHECK_FALSE(containsStage(stages, AmpEnvStage::Sustain));

                        if (h == 128 && gate)
                        {
                            const int checkFrame = std::max(atkFrames + 10, 64);
                            CHECK(traceVec[static_cast<std::size_t>(checkFrame)] == peak);
                            CHECK(traceVec[static_cast<std::size_t>(relBlock * kBlock - 1)] == peak);
                        }
                        if (h == 0 && r == 128 && ! gate)
                        {
                            const int checkFrame = std::min(atkFrames + 64, static_cast<int>(traceVec.size()) - 1);
                            const float expectedLevel = (a == 0) ? peak : 0.0f;
                            CHECK(traceVec[static_cast<std::size_t>(checkFrame)] == expectedLevel);
                            CHECK(envVec.stage() == AmpEnvStage::Release);
                            CHECK_FALSE(envVec.finished());
                        }
                        if (r == 0 && h != 128)
                        {
                            const int totalHold = holdFrames == AmpEnvTables::kInfinite ? 0 : holdFrames;
                            const int endIdx = totalHold + AmpEnvTables::kDeclickFrames;
                            if (endIdx + kBlock < static_cast<int>(traceVec.size()))
                                CHECK(traceVec[static_cast<std::size_t>(endIdx + kBlock)] == 0.0f);
                        }
                    }

    // Modulation pushing effective (decay=5, sustain=64) back to (0, 127) must also skip Decay/Sustain.
    AmpEnvelopeBank bank;
    bank.prepare(kRate);
    bank.setParams(0, adsrParams(0, 128, 5, 64, 0), 120.0);
    const ModValue killDecay{-1.0f, 0.0f, false};
    const ModValue fullSustain{1.0f, 0.0f, false};
    bank.setModulation(0, AmpEnvField::Decay, &killDecay);
    bank.setModulation(0, AmpEnvField::Sustain, &fullSustain);
    bank.trigger(hit(0), true);
    alignas(16) float g[kBlock];
    for (int b = 0; b < 4; ++b)
    {
        bank.renderGain(0, g);
        CHECK(bank.stage(0) == AmpEnvStage::Hold);
        CHECK(g[kBlock - 1] == peak);
    }
}

TEST_CASE("b6e engine: ADSR stage transitions (hold=INF, hold=0, finite hold, hold<attack)", "[b6e][engine][ampenv]")
{
    AmpEnvTables tables;
    tables.prepare(kRate);
    const float peak = AmpEnvTables::velocityLevel(127);

    SECTION("adsr with hold=INF or hold=0 skips Hold and enters Decay directly")
    {
        for (const auto& [d, s] : {std::pair{20, 64}, std::pair{0, 64}, std::pair{20, 127}})
            for (const int h : {128, 0})
                for (const int a : {0, 20})
                {
                    CAPTURE(d, s, h, a);
                    AmpEnvelope env = makeEnv(adsrParams(a, h, d, s, 20));
                    env.trigger(hit(0), true);
                    std::vector<AmpEnvStage> stages;
                    std::vector<float> trace;
                    trace.reserve(250 * kBlock);
                    alignas(16) float g[kBlock];
                    for (int b = 0; b < 250; ++b)
                    {
                        env.renderGain(g);
                        for (const float sample : g)
                            trace.push_back(sample);
                        pushUniqueStage(stages, env.stage());
                    }
                    const float expectedSus = peak * (static_cast<float>(s) / 127.0f);
                    CHECK_FALSE(containsStage(stages, AmpEnvStage::Hold));
                    if (d > 0)
                    {
                        REQUIRE(containsStage(stages, AmpEnvStage::Decay));
                    }
                    else
                    {
                        const int atkFrames = tables.attack(static_cast<std::uint8_t>(a), false).frames;
                        REQUIRE(atkFrames + AmpEnvTables::kDeclickFrames < static_cast<int>(trace.size()));
                        CHECK(trace[static_cast<std::size_t>(atkFrames)] < peak);
                        for (int i = 0; i < AmpEnvTables::kDeclickFrames - 1; ++i)
                        {
                            const float cur = trace[static_cast<std::size_t>(atkFrames + i)];
                            CHECK(cur > expectedSus);
                            if (i > 0)
                                CHECK(cur < trace[static_cast<std::size_t>(atkFrames + i - 1)]);
                        }
                        CHECK(trace[static_cast<std::size_t>(atkFrames + AmpEnvTables::kDeclickFrames - 1)] ==
                              expectedSus);
                        CHECK(trace[static_cast<std::size_t>(atkFrames + AmpEnvTables::kDeclickFrames)] == expectedSus);
                    }
                    CHECK(stages.back() == AmpEnvStage::Sustain);
                    CHECK(env.currentGain() == expectedSus);
                }
    }

    SECTION("finite hold > attack runs Attack -> Hold -> Decay -> Sustain in strict order")
    {
        AmpEnvelope env = makeEnv(adsrParams(20, 30, 20, 64, 20));
        env.trigger(hit(0), true);
        std::vector<AmpEnvStage> stages;
        alignas(16) float g[kBlock];
        for (int b = 0; b < 350; ++b)
        {
            env.renderGain(g);
            pushUniqueStage(stages, env.stage());
        }
        const std::vector<AmpEnvStage> expected{
            AmpEnvStage::Attack,
            AmpEnvStage::Hold,
            AmpEnvStage::Decay,
            AmpEnvStage::Sustain,
        };
        REQUIRE(stages == expected);
        CHECK(env.currentGain() == peak * (64.0f / 127.0f));
    }

    SECTION("finite hold < attack cuts attack short and enters Decay without Hold")
    {
        AmpEnvelope env = makeEnv(adsrParams(30, 20, 20, 64, 20));
        env.trigger(hit(0), true);
        std::vector<AmpEnvStage> stages;
        alignas(16) float g[kBlock];
        for (int b = 0; b < 300; ++b)
        {
            env.renderGain(g);
            pushUniqueStage(stages, env.stage());
        }
        CHECK_FALSE(containsStage(stages, AmpEnvStage::Hold));
        const std::vector<AmpEnvStage> expected{
            AmpEnvStage::Attack,
            AmpEnvStage::Decay,
            AmpEnvStage::Sustain,
        };
        CHECK(stages == expected);
        CHECK(env.currentGain() == peak * (64.0f / 127.0f));
    }
}

TEST_CASE("b6e engine: decay tables, linear/geometric curves, exact snap and scalar/SIMD parity",
          "[b6e][engine][ampenv]")
{
    base::os::ScopedDenormalsOff ftz;
    AmpEnvTables tables;
    tables.prepare(kRate);
    tables.setTempo(120.0);

    for (const bool sync : {false, true})
    {
        for (int i = 0; i <= 127; ++i)
        {
            const auto idx = static_cast<std::uint8_t>(i);
            const auto d = tables.decay(idx, sync);
            const auto r = tables.release(idx, sync);
            CHECK(d.frames == r.frames);
            CHECK(std::bit_cast<std::uint64_t>(d.rho) == std::bit_cast<std::uint64_t>(r.rho));
        }
        CHECK(tables.decay(128, sync).frames == tables.release(127, sync).frames);
        CHECK(tables.decay(128, sync).rho == tables.release(127, sync).rho);
    }

    CHECK(tables.decay(0, false).frames == AmpEnvTables::kDeclickFrames);
    CHECK(tables.decay(1, false).frames == 276);
    CHECK(tables.decay(127, false).frames == framesOf(8.125));

    const float peak = AmpEnvTables::velocityLevel(127);

    SECTION("decay=0, sustain=64 ramps down linearly in exactly kDeclickFrames (32)")
    {
        const float sus = peak * (64.0f / 127.0f);
        AmpEnvelope envVec = makeEnv(adsrParams(0, 0, 0, 64, 0, false, false));
        AmpEnvelope envScal = makeEnv(adsrParams(0, 0, 0, 64, 0, false, false));
        envVec.useScalarKernels(false);
        envScal.useScalarKernels(true);

        envVec.trigger(hit(0), true);
        envScal.trigger(hit(0), true);
        const auto gV = renderTrace(envVec, 2);
        const auto gS = renderTrace(envScal, 2);
        CHECK(sameBits(gV, gS));
        CHECK(gV[0] < peak);
        CHECK(gV[0] > sus);
        CHECK(gV[AmpEnvTables::kDeclickFrames - 2] > sus);
        CHECK(gV[AmpEnvTables::kDeclickFrames - 1] == sus);
        CHECK(gV[AmpEnvTables::kDeclickFrames] == sus);
        CHECK(envVec.stage() == AmpEnvStage::Sustain);
    }

    SECTION("linear and geometric decay match closed form, snap exactly, and stay bit-exact scalar vs vector")
    {
        const int dIdx = 20;
        const int sIdx = 64;
        const float sus = peak * (static_cast<float>(sIdx) / 127.0f);
        const auto seg = tables.decay(static_cast<std::uint8_t>(dIdx), false);
        const int blocks = (seg.frames / kBlock) + 4;

        for (const bool geo : {false, true})
        {
            CAPTURE(geo);
            AmpEnvelope envVec = makeEnv(adsrParams(0, 0, dIdx, sIdx, 20, false, geo));
            AmpEnvelope envScal = makeEnv(adsrParams(0, 0, dIdx, sIdx, 20, false, geo));
            envVec.useScalarKernels(false);
            envScal.useScalarKernels(true);

            envVec.trigger(hit(0), true);
            envScal.trigger(hit(0), true);
            const auto gV = renderTrace(envVec, blocks);
            const auto gS = renderTrace(envScal, blocks);
            CHECK(sameBits(gV, gS));

            const auto endIdx = static_cast<std::size_t>(seg.frames - 1);
            CHECK(gV[endIdx] == sus);
            CHECK(gV[endIdx + 1] == sus);
            CHECK(envVec.stage() == AmpEnvStage::Sustain);

            if (! geo)
            {
                const double slope = (static_cast<double>(sus) - static_cast<double>(peak)) / seg.frames;
                for (const int n : {1, 37, seg.frames / 2, seg.frames - 1})
                {
                    const double expected = static_cast<double>(peak) + slope * n;
                    CHECK(gV[static_cast<std::size_t>(n - 1)] == Catch::Approx(expected).margin(1e-6));
                }
            }
            else
            {
                const double span = static_cast<double>(peak) - static_cast<double>(sus);
                for (const int n : {1, 37, seg.frames / 2, seg.frames - 2})
                {
                    const double expected = static_cast<double>(sus) + span * std::pow(seg.rho, n);
                    CHECK(gV[static_cast<std::size_t>(n - 1)] == Catch::Approx(expected).margin(1e-5));
                }
                const double residualRatio = (static_cast<double>(gV[endIdx - 1]) - static_cast<double>(sus)) / span;
                CHECK(residualRatio == Catch::Approx(AmpEnvTables::kReleaseResidual).margin(1e-5));
            }
        }
    }
}

TEST_CASE("b6e engine: EvRelease from all 4 active stages, noteId guard, AllOff, One-Shot, and sustain=0",
          "[b6e][engine][ampenv]")
{
    AmpEnvTables tables;
    tables.prepare(kRate);
    const float peak = AmpEnvTables::velocityLevel(127);

    struct StageCase
    {
        const char* name;
        AmpEnvParams params;
        int waitBlocks;
        AmpEnvStage expectedStage;
    };
    const std::array<StageCase, 4> cases{{
        {"Attack", adsrParams(20, 30, 20, 64, 20), 2, AmpEnvStage::Attack},
        {"Hold", adsrParams(0, 30, 20, 64, 20), 2, AmpEnvStage::Hold},
        {"Decay", adsrParams(0, 0, 20, 64, 20), 2, AmpEnvStage::Decay},
        {"Sustain", adsrParams(0, 0, 0, 64, 20), 2, AmpEnvStage::Sustain},
    }};

    for (const auto& sc : cases)
    {
        SECTION(sc.name)
        {
            AmpEnvelope env = makeEnv(sc.params);
            env.trigger(hit(0, 127, NoteKind::On, NoteSource::Pad, 0, nullptr, 42), true);
            (void)renderTrace(env, sc.waitBlocks);
            REQUIRE(env.stage() == sc.expectedStage);

            // Mismatched noteId must be ignored.
            env.trigger(noteOff(0, 999), false);
            (void)renderTrace(env, 1);
            CHECK(env.stage() == sc.expectedStage);

            // Matching noteId enters Release and finishes at Idle.
            env.trigger(noteOff(0, 42), false);
            (void)renderTrace(env, 1);
            CHECK(env.stage() == AmpEnvStage::Release);
            (void)renderTrace(env, 120);
            CHECK(env.stage() == AmpEnvStage::Idle);
            CHECK(env.finished());

            // AllOff always releases regardless of noteId.
            AmpEnvelope envAll = makeEnv(sc.params);
            envAll.trigger(hit(0, 127, NoteKind::On, NoteSource::Pad, 0, nullptr, 77), true);
            (void)renderTrace(envAll, sc.waitBlocks);
            REQUIRE(envAll.stage() == sc.expectedStage);
            envAll.trigger(allOff(0), false);
            (void)renderTrace(envAll, 1);
            CHECK(envAll.stage() == AmpEnvStage::Release);
        }
    }

    SECTION("One-Shot decays to sustainLevel_ then enters Release; RELEASE=INF holds sustainLevel_")
    {
        AmpEnvTables t;
        t.prepare(kRate);
        const int dFrames = t.decay(20, false).frames;
        const float sus = peak * (64.0f / 127.0f);

        // Finite release: Decay -> Release -> Idle.
        AmpEnvelope finiteRel = makeEnv(adsrParams(0, 0, 20, 64, 20));
        finiteRel.trigger(hit(0), false);
        std::vector<AmpEnvStage> stages;
        alignas(16) float g[kBlock];
        for (int b = 0; b < (dFrames / kBlock) + 120; ++b)
        {
            finiteRel.renderGain(g);
            pushUniqueStage(stages, finiteRel.stage());
        }
        CHECK(stages.front() == AmpEnvStage::Decay);
        CHECK(containsStage(stages, AmpEnvStage::Release));
        CHECK_FALSE(containsStage(stages, AmpEnvStage::Sustain));
        CHECK(stages.back() == AmpEnvStage::Idle);
        CHECK(finiteRel.finished());

        // Infinite release: holds sustainLevel_ forever in Release.
        AmpEnvelope infRel = makeEnv(adsrParams(0, 0, 20, 64, 128));
        infRel.trigger(hit(0), false);
        const auto trace = renderTrace(infRel, (dFrames / kBlock) + 20);
        CHECK(trace[static_cast<std::size_t>(dFrames - 1)] == sus);
        CHECK(infRel.stage() == AmpEnvStage::Release);
        CHECK_FALSE(infRel.finished());
        CHECK(infRel.currentGain() == sus);
    }

    SECTION("sustain=0 reaches exact 0.0f and Release enters Idle immediately")
    {
        AmpEnvelope gated = makeEnv(adsrParams(0, 0, 0, 0, 20));
        gated.trigger(hit(0), true);
        const auto gTrace = renderTrace(gated, 2);
        CHECK(gTrace[AmpEnvTables::kDeclickFrames - 1] == 0.0f);
        CHECK(gated.stage() == AmpEnvStage::Sustain);
        CHECK(gated.currentGain() == 0.0f);
        gated.trigger(noteOff(0, 1), false);
        (void)renderTrace(gated, 1);
        CHECK(gated.stage() == AmpEnvStage::Idle);
        CHECK(gated.finished());

        AmpEnvelope oneShot = makeEnv(adsrParams(0, 0, 0, 0, 20));
        oneShot.trigger(hit(0), false);
        const auto oTrace = renderTrace(oneShot, 2);
        CHECK(oTrace[AmpEnvTables::kDeclickFrames - 1] == 0.0f);
        CHECK(oneShot.stage() == AmpEnvStage::Idle);
        CHECK(oneShot.finished());
    }
}

TEST_CASE("b6e engine: live bypassChanged during Decay, Sustain, and finite Hold", "[b6e][engine][ampenv]")
{
    AmpEnvTables tables;
    tables.prepare(kRate);
    const int ramp = tables.bypassRampFrames();
    const float peak = AmpEnvTables::velocityLevel(127);

    SECTION("bypass on/off during Decay (gated) ramps to 1.0f then linearly to sustainLevel_ -> Sustain")
    {
        const AmpEnvParams on = [&]
        {
            auto p = adsrParams(0, 0, 20, 64, 20);
            p.bypass = true;
            return p;
        }();
        const AmpEnvParams off = adsrParams(0, 0, 20, 64, 20);
        const float sus = peak * (64.0f / 127.0f);

        AmpEnvelope env = makeEnv(off);
        env.trigger(hit(0), true);
        (void)renderTrace(env, 2);
        REQUIRE(env.stage() == AmpEnvStage::Decay);

        env.setParams(on, 120.0);
        CHECK(env.stage() == AmpEnvStage::BypassIn);
        const auto inTrace = renderTrace(env, 4);
        CHECK(inTrace[static_cast<std::size_t>(ramp - 1)] == 1.0f);
        CHECK(env.stage() == AmpEnvStage::Bypass);

        env.setParams(off, 120.0);
        CHECK(env.stage() == AmpEnvStage::Decay);
        const auto outTrace = renderTrace(env, 4);
        CHECK(outTrace[static_cast<std::size_t>(ramp - 1)] == sus);
        CHECK(env.stage() == AmpEnvStage::Sustain);
    }

    SECTION("bypass on/off during Sustain (gated vs One-Shot past holdEnd_)")
    {
        const AmpEnvParams on = [&]
        {
            auto p = adsrParams(0, 0, 0, 64, 20);
            p.bypass = true;
            return p;
        }();
        const AmpEnvParams off = adsrParams(0, 0, 0, 64, 20);
        const float sus = peak * (64.0f / 127.0f);

        AmpEnvelope gated = makeEnv(off);
        gated.trigger(hit(0), true);
        (void)renderTrace(gated, 2);
        REQUIRE(gated.stage() == AmpEnvStage::Sustain);
        gated.setParams(on, 120.0);
        CHECK(gated.stage() == AmpEnvStage::BypassIn);
        (void)renderTrace(gated, 4);
        CHECK(gated.stage() == AmpEnvStage::Bypass);
        gated.setParams(off, 120.0);
        CHECK(gated.stage() == AmpEnvStage::Decay);
        const auto gOut = renderTrace(gated, 4);
        CHECK(gOut[static_cast<std::size_t>(ramp - 1)] == sus);
        CHECK(gated.stage() == AmpEnvStage::Sustain);

        // One-Shot bypassed past holdEnd_ calls startRelease when bypass turns off.
        const AmpEnvParams onOs = [&]
        {
            auto p = adsrParams(0, 0, 20, 64, 20);
            p.bypass = true;
            return p;
        }();
        const AmpEnvParams offOs = adsrParams(0, 0, 20, 64, 20);
        AmpEnvelope os = makeEnv(offOs);
        os.trigger(hit(0), false);
        (void)renderTrace(os, 2);
        REQUIRE(os.stage() == AmpEnvStage::Decay);
        os.setParams(onOs, 120.0);
        CHECK(os.stage() == AmpEnvStage::BypassIn);
        (void)renderTrace(os, 4);
        CHECK(os.stage() == AmpEnvStage::Bypass);
        os.setParams(offOs, 120.0);
        CHECK(os.stage() == AmpEnvStage::Release);
    }

    SECTION("bypass on/off during finite Hold before holdEnd_ resumes Attack -> Hold -> Decay -> Sustain")
    {
        const AmpEnvParams off = adsrParams(0, 30, 20, 64, 20);
        AmpEnvParams on = off;
        on.bypass = true;

        AmpEnvelope env = makeEnv(off);
        env.trigger(hit(0), true);
        (void)renderTrace(env, 2); // age = 128 << holdEnd(30) = 11025
        REQUIRE(env.stage() == AmpEnvStage::Hold);

        env.setParams(on, 120.0);
        CHECK(env.stage() == AmpEnvStage::BypassIn);
        (void)renderTrace(env, 3); // age = 320 << 11025
        REQUIRE(env.stage() == AmpEnvStage::Bypass);

        env.setParams(off, 120.0);
        CHECK(env.stage() == AmpEnvStage::Attack);

        std::vector<AmpEnvStage> stages;
        pushUniqueStage(stages, env.stage());
        alignas(16) float g[kBlock];
        for (int b = 0; b < 320; ++b)
        {
            env.renderGain(g);
            pushUniqueStage(stages, env.stage());
        }
        const std::vector<AmpEnvStage> expected{
            AmpEnvStage::Attack,
            AmpEnvStage::Hold,
            AmpEnvStage::Decay,
            AmpEnvStage::Sustain,
        };
        CHECK(stages == expected);
        CHECK(env.currentGain() == peak * (64.0f / 127.0f));
    }
}

TEST_CASE("b6e engine: SceneImage clamping and injective 16x16 rack/track propagation", "[b6e][engine][scene]")
{
    auto proj = std::make_unique<model::Project>();
    const double nanVal = std::numeric_limits<double>::quiet_NaN();
    const double infVal = std::numeric_limits<double>::infinity();

    SECTION("non-finite and out-of-range decay/sustain values clamp to [0, 127]")
    {
        struct ClampCase
        {
            double in;
            std::uint8_t expected;
        };
        const std::array<ClampCase, 6> cases{{
            {nanVal, 0},
            {infVal, 0},
            {-infVal, 0},
            {-0.5, 0},
            {1.5, 127},
            {0.5, 64},
        }};
        for (const auto& c : cases)
        {
            model::Track t{};
            t.ampEnv.decay = c.in;
            t.ampEnv.sustain = c.in;
            const auto im = engine::scene::trackImageOf(t);
            CHECK(im.env.decay == c.expected);
            CHECK(im.env.sustain == c.expected);
        }
    }

    SECTION("injective 16x16 propagation across all 16 Racks x 16 Tracks")
    {
        auto eng = std::make_unique<engine::Engine>();
        eng->prepare(engine::EngineConfig{});
        eng->switcher().setUnit(engine::seq::SwitchUnit::Off);

        for (int r = 0; r < base::kRacks; ++r)
        {
            for (int t = 0; t < base::kTracks; ++t)
            {
                const int dIdx = r * 8 + (t % 8);
                const int sIdx = t * 8 + (r % 8);
                auto& tr = proj->scenes[static_cast<std::size_t>(r)].tracks[static_cast<std::size_t>(t)];
                tr.ampEnv.decay = static_cast<double>(dIdx) / 127.0;
                tr.ampEnv.sustain = static_cast<double>(sIdx) / 127.0;
            }
            const auto im = engine::scene::buildSceneImage(*proj, r, eng->fx());
            REQUIRE(im != nullptr);
            for (int t = 0; t < base::kTracks; ++t)
            {
                const int dIdx = r * 8 + (t % 8);
                const int sIdx = t * 8 + (r % 8);
                CHECK(im->tracks[static_cast<std::size_t>(t)].env.decay == dIdx);
                CHECK(im->tracks[static_cast<std::size_t>(t)].env.sustain == sIdx);
            }
            eng->installScene(*im);
        }

        for (int r = 0; r < base::kRacks; ++r)
        {
            eng->switcher().request(r, 0);
            eng->processBlock();
            eng->activateScene(r);
            CHECK(eng->currentScene() == r);
            for (int t = 0; t < base::kTracks; ++t)
            {
                const int dIdx = r * 8 + (t % 8);
                const int sIdx = t * 8 + (r % 8);
                CHECK(eng->envelope(r, t).decay == dIdx);
                CHECK(eng->envelope(r, t).sustain == sIdx);
                CHECK(eng->voicePool().envParams(r, t).decay == dIdx);
                CHECK(eng->voicePool().envParams(r, t).sustain == sIdx);
            }
        }
    }
}

TEST_CASE("b6e engine: TrackModSink, LfoStage, GlobalVoicePool rack isolation and modulated() clamping",
          "[b6e][engine][mod]")
{
    auto rig = notetest::makeRig();
    auto pool = std::make_unique<engine::voice::GlobalVoicePool>();
    pool->prepare(voicetest::kRate, engine::kBlockFrames);
    auto fx = std::make_unique<engine::Engine>();
    fx->prepare(engine::EngineConfig{});

    constexpr int kFocusedRack = 2;
    constexpr int kBgRack = 5;
    constexpr int kTrack = 3;

    rig->sources.setVoicePool(pool.get());
    rig->sources.setFocusedRack(kFocusedRack);

    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);

    voicetest::TestBuffer buf(notetest::dc(4096, 0.5f));
    const auto pb = voicetest::playback(0, engine::voice::kWholeSample, true);
    const AmpEnvParams env = adsrParams(0, 128, 20, 64, 20);

    NoteEvent evFocus = hit(0, 127, NoteKind::On, NoteSource::Pad, kTrack, nullptr, 101);
    evFocus.rack = kFocusedRack;
    const int slotFocus = pool->trigger(evFocus, 0, buf.get(), pb, env, 0.0f, true);
    REQUIRE(slotFocus >= 0);

    NoteEvent evBg = hit(0, 127, NoteKind::On, NoteSource::Pad, kTrack, nullptr, 202);
    evBg.rack = kBgRack;
    const int slotBg = pool->trigger(evBg, 0, buf.get(), pb, env, 0.0f, true);
    REQUIRE(slotBg >= 0);

    // Modulate Decay and Sustain on focused rack via TrackModSink.
    const ModValue mvDecay{30.0f / 127.0f, 0.0f, false};
    const ModValue mvSustain{-24.0f / 127.0f, 0.0f, false};
    REQUIRE(sink.modulate(kTrack, ParamId::EnvDecay, mvDecay));
    REQUIRE(sink.modulate(kTrack, ParamId::EnvSustain, mvSustain));

    CHECK(rig->sources.envelopes().modulated(kTrack, AmpEnvField::Decay, 20) == 50);
    CHECK(rig->sources.envelopes().modulated(kTrack, AmpEnvField::Sustain, 64) == 40);
    CHECK(pool->envelopes().modulated(slotFocus, AmpEnvField::Decay, 20) == 50);
    CHECK(pool->envelopes().modulated(slotFocus, AmpEnvField::Sustain, 64) == 40);

    // Background rack voice slot must remain completely unaffected.
    CHECK(pool->envelopes().modulated(slotBg, AmpEnvField::Decay, 20) == 20);
    CHECK(pool->envelopes().modulated(slotBg, AmpEnvField::Sustain, 64) == 64);

    // A newly triggered slot on (kFocusedRack, kTrack) inherits the modulation via applyTrackEnvModToSlot.
    NoteEvent evNew = hit(0, 127, NoteKind::On, NoteSource::Pad, kTrack, nullptr, 303);
    evNew.rack = kFocusedRack;
    const int slotNew = pool->trigger(evNew, 0, buf.get(), pb, env, 0.0f, true);
    REQUIRE(slotNew >= 0);
    CHECK(pool->envelopes().modulated(slotNew, AmpEnvField::Decay, 20) == 50);
    CHECK(pool->envelopes().modulated(slotNew, AmpEnvField::Sustain, 64) == 40);

    // Release clears SourceBank, active focused slots, and subsequent triggers.
    sink.release(kTrack, ParamId::EnvDecay);
    sink.release(kTrack, ParamId::EnvSustain);
    CHECK(rig->sources.envelopes().modulated(kTrack, AmpEnvField::Decay, 20) == 20);
    CHECK(rig->sources.envelopes().modulated(kTrack, AmpEnvField::Sustain, 64) == 64);
    CHECK(pool->envelopes().modulated(slotFocus, AmpEnvField::Decay, 20) == 20);
    CHECK(pool->envelopes().modulated(slotFocus, AmpEnvField::Sustain, 64) == 64);
    CHECK(pool->envelopes().modulated(slotNew, AmpEnvField::Decay, 20) == 20);
    CHECK(pool->envelopes().modulated(slotNew, AmpEnvField::Sustain, 64) == 64);

    // Clamping boundaries of AmpEnvelopeLanes::modulated() for Decay and Sustain.
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    for (const auto field : {AmpEnvField::Decay, AmpEnvField::Sustain})
    {
        const ModValue mvNan{nanVal, 0.0f, false};
        rig->sources.envelopes().setModulation(kTrack, field, &mvNan);
        CHECK(rig->sources.envelopes().modulated(kTrack, field, 64) == 0);

        const ModValue mvNeg{-10.0f, 0.0f, false};
        rig->sources.envelopes().setModulation(kTrack, field, &mvNeg);
        CHECK(rig->sources.envelopes().modulated(kTrack, field, 64) == 0);

        const ModValue mvPos{10.0f, 0.0f, false};
        rig->sources.envelopes().setModulation(kTrack, field, &mvPos);
        CHECK(rig->sources.envelopes().modulated(kTrack, field, 64) == 127);

        rig->sources.envelopes().setModulation(kTrack, field, nullptr);
    }

    // End-to-end LfoStage -> ModMatrix::applyBlock -> TrackModSink using Engine's own stages.
    fx->setFocusedRack(0);
    LfoParams lp{};
    lp.bypass = false;
    lp.speed = 64.0f;
    lp.phase = 32;
    lp.depth = 100;
    lp.targets[0] = {ParamId::EnvDecay, 100, engine::mod::LfoTargetKind::Catalogue, 0, 0};
    lp.targets[1] = {ParamId::EnvSustain, -100, engine::mod::LfoTargetKind::Catalogue, 0, 0};
    fx->lfos().setParams(0, 1, lp);

    engine::BlockContext ctx{};
    ctx.sampleRate = kRate;
    ctx.frames = engine::kBlockFrames;
    ctx.bpm = 120.0;
    ctx.startedThisBlock = true;
    ctx.playing = true;

    TrackModSink engSink;
    engSink.attach(&fx->sources(), &fx->mixer());
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 4; ++b)
        {
            ctx.startedThisBlock = (b == 0);
            fx->lfos().process(ctx, 0, {}, fx->matrix());
            fx->matrix().applyBlock(fx->fx(), engSink);
        }
    }
    CHECK(fx->matrix().modulated(1, ParamId::EnvDecay));
    CHECK(fx->matrix().modulated(1, ParamId::EnvSustain));
    CHECK(fx->lfos().appliedTarget(1, 0) == ParamId::EnvDecay);
    CHECK(fx->lfos().appliedTarget(1, 1) == ParamId::EnvSustain);
    CHECK(fx->matrix().value(1, ParamId::EnvDecay).offset01 != 0.0f);
    CHECK(fx->matrix().value(1, ParamId::EnvSustain).offset01 != 0.0f);
    CHECK(fx->sources().envelopes().modulated(1, AmpEnvField::Decay, 64) != 64);
    CHECK(fx->sources().envelopes().modulated(1, AmpEnvField::Sustain, 64) != 64);
}
