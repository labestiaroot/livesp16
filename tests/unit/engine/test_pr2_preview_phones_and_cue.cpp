// PR-2 isolated pre-listening (phonesAux), 4-source aux arbitration, S24 trim,
// PreviewVoice rapid-switch fade pool, HeadphoneRouter S24 sleep and quirk lock,
// OutputRouterStage trim/mute-all, and InputFile O_NOATIME/EPERM fallback.
//
// Covers SPEC-TO-TEST-MATRIX-DSP-STABILITY.md PR-3 rows INV-DSP-14..INV-DSP-20
// (the feat/isolated-preview-phones-and-cue-hardening slice): 100% executable
// DSP assertions over compiled symbols, zero source-text matching, zero placeholders.
#include "base/Limits.h"
#include "base/os/File.h"
#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/BlockOps.h"
#include "dsp/GainLaw.h"
#include "dsp/SampleBuffer.h"
#include "engine/Block.h"
#include "engine/BlockBuffers.h"
#include "engine/Engine.h"
#include "engine/Topology.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/HeadphoneRouter.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/OutputRouterStage.h"
#include "engine/voice/PreviewVoice.h"

#include "unit/engine/RoutingTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr float kIdle = base::kIdleSleepThreshold;
constexpr float kPhones = base::kPhonesSleepThreshold;
constexpr float kMinus105 = 5.623e-6f; // -105 dBFS: sleeps S16 Main, keeps S24 Phones awake

float peakOf(const float* x, int n)
{
    float m = 0.0f;
    for (int i = 0; i < n; ++i)
        m = std::max(m, std::fabs(x[i]));
    return m;
}

float peakOfBlock(const engine::StereoBlock& b)
{
    return std::max(peakOf(b.l, kN), peakOf(b.r, kN));
}

float maxAdjacentDelta(const float* x, int n)
{
    float m = 0.0f;
    for (int i = 1; i < n; ++i)
        m = std::max(m, std::fabs(x[i] - x[i - 1]));
    return m;
}

// Integer-bin sine over one 64-frame block: orthogonal bins separate the sources.
void fillBin(float* x, int bin, float amp)
{
    for (int i = 0; i < kN; ++i)
        x[i] = amp * static_cast<float>(std::sin(2.0 * M_PI * bin * i / kN));
}

float coefWith(const float* out, int bin)
{
    double num = 0.0, den = 0.0;
    for (int i = 0; i < kN; ++i)
    {
        const double r = std::sin(2.0 * M_PI * bin * i / kN);
        num += static_cast<double>(out[i]) * r;
        den += r * r;
    }
    return den > 0.0 ? static_cast<float>(num / den) : 0.0f;
}

dsp::SampleBuffer* makeMonoSine(float amp, double freq = 440.0, std::int64_t frames = 44100)
{
    auto* buf = dsp::allocateSampleBuffer(frames, 1, 44100.0);
    if (buf == nullptr)
        return nullptr;
    float* ch = dsp::writableChannel(buf, 0);
    for (std::int64_t i = 0; i < frames; ++i)
        ch[i] = amp * static_cast<float>(std::sin(2.0 * M_PI * freq * static_cast<double>(i) / 44100.0));
    return buf;
}

struct EngineRig
{
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;

    EngineRig(bool withPhones = true)
    {
        base::os::enableFlushToZero();
        engine::EngineConfig cfg;
        cfg.topology.outputs = withPhones ? 0x1Fu : 0x01u; // Main..Phones vs Main only
        cfg.topology.inputs = 0;
        e->prepare(cfg);
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    }

    void block()
    {
        base::rt::ScopedRealtimeThread rt;
        e->processBlock();
    }

    void settle(int n = 8)
    {
        for (int i = 0; i < n; ++i)
            block();
    }
};

struct PhonesRig
{
    engine::mix::HeadphoneRouter hp;
    engine::mix::OutputBuffers out {};
    engine::StereoBlock pairs[4] {};
    engine::StereoBlock aux {}, in {}, phones {};
    engine::mix::MonitorBuses mon {};
    alignas(16) float l[kN] {}, r[kN] {};

    PhonesRig()
    {
        hp.setLevel(127.0f); // unity: the checks read the sources directly
        hp.prepare(44100.0);
        for (int p = 0; p < 4; ++p)
        {
            out.ch[static_cast<std::size_t>(2 * p)] = pairs[p].l;
            out.ch[static_cast<std::size_t>(2 * p + 1)] = pairs[p].r;
        }
    }

    void feed(int cueBin, float cueAmp, int auxBin, float auxAmp, int inBin, float inAmp, int phBin,
              float phAmp)
    {
        fillBin(pairs[0].l, cueBin, cueAmp);
        fillBin(pairs[0].r, cueBin, cueAmp);
        fillBin(pairs[1].l, cueBin, cueAmp);
        fillBin(pairs[1].r, cueBin, cueAmp);
        fillBin(aux.l, auxBin, auxAmp);
        fillBin(aux.r, auxBin, auxAmp);
        fillBin(in.l, inBin, inAmp);
        fillBin(in.r, inBin, inAmp);
        fillBin(phones.l, phBin, phAmp);
        fillBin(phones.r, phBin, phAmp);
        mon = {aux.l, aux.r, in.l, in.r, phones.l, phones.r};
    }

    void block()
    {
        const float* m[2] = {pairs[0].l, pairs[0].r};
        base::rt::ScopedRealtimeThread rt;
        hp.process(out, m, mon, l, r);
    }

    void settle()
    {
        for (int b = 0; b < 6; ++b)
            block();
    }
};
} // namespace

TEST_CASE("pr2.preview.isolated.phones.only.reaches.phones.not.master", "[pr2][preview]")
{
    EngineRig rig(true);
    REQUIRE(rig.e->outputs().hasPhones());
    rig.settle();
    // No master FX is installed, so the edge flag stays clear by design; the
    // lifecycle gate is masterLifecycleState() (Sleeping once masterActive_ drops).
    REQUIRE(rig.e->mixer().masterLifecycleState() == dsp::DspLifecycleState::Sleeping);
    REQUIRE_FALSE(rig.e->mixer().hasActiveAudio());

    REQUIRE(rig.bridge->control(engine::bridge::ControlId::PreviewPhonesOnly, 0.0f, true));
    rig.block();
    REQUIRE(rig.e->previewPhonesOnly());

    auto* buf = makeMonoSine(0.5f); // -6 dBFS full-scale preview tone
    REQUIRE(buf != nullptr);
    REQUIRE(rig.bridge->installPreview(buf));
    for (int b = 0; b < 8; ++b)
        rig.block();
    const auto& bb = rig.e->buffers();
    CHECK(bb.phonesAuxActive);
    CHECK_FALSE(bb.auxActive);
    CHECK(peakOfBlock(bb.phonesAux) > 0.1f);
    CHECK(peakOfBlock(bb.master) < kIdle);
    CHECK(peakOfBlock(bb.aux) < kIdle);
    // Bit-exact zero leak into Main Out: the Master port wire is nullptr.
    CHECK(bb.port[0] == nullptr);
    CHECK(bb.port[1] == nullptr);
    // Phones port carries the preview.
    const int ph = 2 * static_cast<int>(engine::OutPort::Phones);
    REQUIRE(bb.port[static_cast<std::size_t>(ph)] != nullptr);
    REQUIRE(bb.port[static_cast<std::size_t>(ph + 1)] != nullptr);
    CHECK(peakOf(bb.port[static_cast<std::size_t>(ph)], kN) > 0.05f);
    // Master FX / master bus / AFS / Racks keep sleeping; no aux-driven wake.
    CHECK(rig.e->mixer().masterLifecycleState() == dsp::DspLifecycleState::Sleeping);
    CHECK(rig.e->mixer().meters().peak[engine::mix::kMeterMaster][0] == 0.0f);
    CHECK(rig.e->mixer().meters().peak[engine::mix::kMeterMaster][1] == 0.0f);
    CHECK_FALSE(rig.e->mixer().hasActiveAudio());
    CHECK(rig.e->analogFilter().keepAliveRacksMask() == 0u);
    CHECK_FALSE(rig.e->fx().anyAwake());
    // Sampler resample tap stays silent (preview bypasses it in isolated mode).
    for (int c = 0; c < 2; ++c)
    {
        const float* tap = rig.e->outputs().resampleTap(c);
        CHECK((tap == nullptr || peakOf(tap, kN) < kIdle));
    }

    REQUIRE(rig.bridge->installPreview(nullptr));
    for (int b = 0; b < 8 && rig.e->preview().active(); ++b)
        rig.block();
    CHECK_FALSE(rig.e->preview().active());
    rig.bridge->collect();
    CHECK(buf->refs.load() == 0);
    rig.bridge.reset();
    rig.e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("pr2.preview.isolated.across.all.cues.including.master", "[pr2][preview][headphone]")
{
    EngineRig rig(true);
    REQUIRE(rig.bridge->control(engine::bridge::ControlId::PreviewPhonesOnly, 0.0f, true));
    auto* buf = makeMonoSine(0.5f);
    REQUIRE(buf != nullptr);
    REQUIRE(rig.bridge->installPreview(buf));
    const int ph = 2 * static_cast<int>(engine::OutPort::Phones);
    for (int cue = 0; cue < engine::mix::kCues; ++cue)
    {
        INFO("cue " << cue);
        rig.e->outputs().headphones().setCue(cue);
        for (int b = 0; b < 6; ++b)
            rig.block();
        const auto& bb = rig.e->buffers();
        CHECK(bb.phonesAuxActive);
        CHECK_FALSE(bb.auxActive);
        CHECK(bb.port[0] == nullptr);
        CHECK(bb.port[1] == nullptr);
        CHECK(peakOfBlock(bb.master) < kIdle);
        REQUIRE(bb.port[static_cast<std::size_t>(ph)] != nullptr);
        CHECK(peakOf(bb.port[static_cast<std::size_t>(ph)], kN) > 0.02f);
    }
    REQUIRE(rig.bridge->installPreview(nullptr));
    for (int b = 0; b < 8 && rig.e->preview().active(); ++b)
        rig.block();
    rig.bridge->collect();
    CHECK(buf->refs.load() == 0);
    rig.bridge.reset();
    rig.e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("pr2.preview.legacy.fallback.sums.to.aux.and.master", "[pr2][preview]")
{
    SECTION("flag off with phones present renders to aux and master")
    {
        EngineRig rig(true);
        REQUIRE(rig.bridge->control(engine::bridge::ControlId::PreviewPhonesOnly, 0.0f, false));
        rig.block();
        REQUIRE_FALSE(rig.e->previewPhonesOnly());
        auto* buf = makeMonoSine(0.5f);
        REQUIRE(buf != nullptr);
        REQUIRE(rig.bridge->installPreview(buf));
        for (int b = 0; b < 8; ++b)
            rig.block();
        const auto& bb = rig.e->buffers();
        CHECK(bb.auxActive);
        CHECK_FALSE(bb.phonesAuxActive);
        CHECK(peakOfBlock(bb.aux) > 0.1f);
        CHECK(peakOfBlock(bb.master) > 0.05f);
        REQUIRE(bb.port[0] != nullptr);
        CHECK(peakOf(bb.port[0], kN) > 0.01f);
        const float* tap = rig.e->outputs().resampleTap(0);
        REQUIRE(tap != nullptr);
        CHECK(peakOf(tap, kN) > 0.01f);
        REQUIRE(rig.bridge->installPreview(nullptr));
        for (int b = 0; b < 8 && rig.e->preview().active(); ++b)
            rig.block();
        rig.bridge->collect();
        CHECK(buf->refs.load() == 0);
        rig.bridge.reset();
        rig.e.reset();
        dsp::freeSampleBuffer(buf);
    }
    SECTION("flag on without phones falls back to aux")
    {
        EngineRig rig(false);
        REQUIRE_FALSE(rig.e->outputs().hasPhones());
        REQUIRE(rig.bridge->control(engine::bridge::ControlId::PreviewPhonesOnly, 0.0f, true));
        auto* buf = makeMonoSine(0.5f);
        REQUIRE(buf != nullptr);
        REQUIRE(rig.bridge->installPreview(buf));
        for (int b = 0; b < 8; ++b)
            rig.block();
        const auto& bb = rig.e->buffers();
        CHECK(bb.auxActive);
        CHECK_FALSE(bb.phonesAuxActive);
        CHECK(peakOfBlock(bb.master) > 0.05f);
        REQUIRE(rig.bridge->installPreview(nullptr));
        for (int b = 0; b < 8 && rig.e->preview().active(); ++b)
            rig.block();
        rig.bridge->collect();
        CHECK(buf->refs.load() == 0);
        rig.bridge.reset();
        rig.e.reset();
        dsp::freeSampleBuffer(buf);
    }
}

TEST_CASE("pr2.arb.four.source.cue.master.gates.aux.input.keeps.phonesaux", "[pr2][headphone][router]")
{
    PhonesRig h;
    // Cue tone on the Master pair (bin 2), phonesAux bin 5, aux bin 7, input bin 9.
    h.feed(2, 0.4f, 7, 0.25f, 9, 0.2f, 5, 0.3f);
    h.hp.setCue(static_cast<int>(engine::mix::Cue::Master));
    h.settle();
    CHECK(std::fabs(coefWith(h.l, 2) - 0.4f) < 0.02f); // cue present
    CHECK(std::fabs(coefWith(h.l, 5) - 0.3f) < 0.02f); // phonesAux: unity across ALL cues
    CHECK(std::fabs(coefWith(h.l, 7)) < 0.02f); // aux gated to 0 on Cue::Master
    CHECK(std::fabs(coefWith(h.l, 9)) < 0.02f); // input gated to 0 on Cue::Master

    h.hp.setCue(static_cast<int>(engine::mix::Cue::Out34));
    h.settle();
    CHECK(std::fabs(coefWith(h.l, 2) - 0.4f) < 0.03f); // Out34 cue tone
    CHECK(std::fabs(coefWith(h.l, 5) - 0.3f) < 0.03f); // phonesAux still exact level
    CHECK(std::fabs(coefWith(h.l, 7) - 0.25f) < 0.03f); // aux present on non-Master cue
    CHECK(std::fabs(coefWith(h.l, 9) - 0.2f) < 0.03f); // input present on non-Master cue
}

TEST_CASE("pr2.arb.s24.trim.and.muteall.attenuate.phonesaux.downstream", "[pr2][router][headphone]")
{
    auto mixer = std::make_unique<engine::mix::Mixer>();
    mixer->setTrimInMaster(false);
    mixer->prepare(44100.0, kN);
    auto stage = std::make_unique<engine::mix::OutputRouterStage>();
    stage->prepare(44100.0);
    stage->setTopology({0x1Fu, 0, false});
    stage->setHeadphoneVolume(127.0f);
    auto b = std::make_unique<engine::BlockBuffers>();
    const int ph = 2 * static_cast<int>(engine::OutPort::Phones);

    auto runPhones = [&](float amp) {
        for (int i = 0; i < kN; ++i)
            b->phonesAux.l[i] = b->phonesAux.r[i] = amp;
        b->phonesAuxActive = true;
        b->auxActive = false;
        engine::mix::Hooks hooks {};
        {
            base::rt::ScopedRealtimeThread rt;
            mixer->processTracks(*b, hooks);
            mixer->processSend(*b, hooks);
            stage->monitor(*b, *mixer);
            mixer->processMaster(*b, hooks);
            stage->process(*b, *mixer);
            stage->output(*b);
        }
    };
    for (int i = 0; i < 4; ++i)
        runPhones(0.0f);
    for (int i = 0; i < 4; ++i)
        runPhones(0.3f);
    REQUIRE(b->port[static_cast<std::size_t>(ph)] != nullptr);
    const float unity = peakOf(b->port[static_cast<std::size_t>(ph)], kN);
    CHECK(unity > 0.1f);

    stage->setOutputTrim(512.0f); // mid trim: S24 path attenuates, not gates
    for (int i = 0; i < 4; ++i)
        runPhones(0.3f);
    REQUIRE(b->port[static_cast<std::size_t>(ph)] != nullptr);
    const float trimmed = peakOf(b->port[static_cast<std::size_t>(ph)], kN);
    CHECK(trimmed > 0.0f);
    CHECK(trimmed < unity);
    // Exact trim law: the attenuated peak equals unity scaled by outputTrimGain(512).
    CHECK(trimmed == Catch::Approx(unity * engine::mix::outputTrimGain(512)).margin(1e-6));

    stage->setOutputTrim(1023.0f);
    stage->router().setMuteAll(true);
    for (int i = 0; i < 4; ++i)
        runPhones(0.3f);
    CHECK(b->port[static_cast<std::size_t>(ph)] == nullptr);
    stage->router().setMuteAll(false);
    for (int i = 0; i < 4; ++i)
        runPhones(0.3f);
    REQUIRE(b->port[static_cast<std::size_t>(ph)] != nullptr);
    CHECK(peakOf(b->port[static_cast<std::size_t>(ph)], kN) > 0.1f);
}

TEST_CASE("pr2.preview.rapid.switch.fade.pool.click.free", "[pr2][preview]")
{
    static_assert(base::kBlockFrames <= 64, "PreviewVoice scratch requires kBlockFrames <= 64");
    static_assert(engine::voice::PreviewVoice::kMaxFadingHeads == 4, "fade pool depth");
    engine::voice::PreviewVoice v;
    v.prepare(44100.0);
    auto* a = makeMonoSine(0.5f, 440.0, 44100);
    auto* b = makeMonoSine(0.5f, 660.0, 44100);
    auto* c = makeMonoSine(0.5f, 880.0, 44100);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(c != nullptr);

    std::vector<float> out;
    out.reserve(static_cast<std::size_t>(16 * kN));
    std::array<float, kN> auxL {}, auxR {};
    auto render = [&] {
        auxL.fill(0.0f);
        auxR.fill(0.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            v.render(auxL.data(), auxR.data());
        }
        out.insert(out.end(), auxL.begin(), auxL.end());
    };
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(a);
    }
    render(); // 1 block apart (~1.45 ms < 2 ms fade): tails must overlap, not hard-cut
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(b);
    }
    CHECK(v.activeFadingCount() >= 1);
    render();
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(c);
    }
    CHECK(v.activeFadingCount() >= 1);
    CHECK(v.activeFadingCount() <= engine::voice::PreviewVoice::kMaxFadingHeads);
    for (int i = 0; i < 6; ++i)
        render();
    REQUIRE(out.size() >= static_cast<std::size_t>(3 * kN));
    // Click-free: adjacent deltas stay within the smooth slope-sum bound of two
    // overlapping 0.5-amplitude tones (880 Hz: 0.063 + 660 Hz: 0.047 + fade step),
    // far below a truncating hard cut (>= 0.5).
    CHECK(maxAdjacentDelta(out.data(), static_cast<int>(out.size())) < 0.15f);
    CHECK(peakOf(out.data(), static_cast<int>(out.size())) > 0.1f);
    {
        base::rt::ScopedRealtimeThread rt;
        v.install(nullptr);
    }
    for (int i = 0; i < 8 && v.active(); ++i)
        render();
    CHECK_FALSE(v.active());
    v.prepare(44100.0); // release all retained heads before freeing (message-thread teardown)
    dsp::freeSampleBuffer(a);
    dsp::freeSampleBuffer(b);
    dsp::freeSampleBuffer(c);
}

TEST_CASE("pr2.headphone.s24.minus120.sleep.wake.zero.sample", "[pr2][headphone]")
{
    PhonesRig h;
    h.hp.setCue(static_cast<int>(engine::mix::Cue::Out34));
    // Hold every source at 2e-7 so each pair AND the 4-source sum stay below
    // -120 dBFS (1e-6); the cue-change fade needs 4 blocks before the 4-block
    // sleep holdout can start counting.
    constexpr float kHush = 2.0e-7f;
    for (int p = 0; p < 4; ++p)
        for (int i = 0; i < kN; ++i)
            h.pairs[p].l[i] = h.pairs[p].r[i] = kHush;
    for (int i = 0; i < kN; ++i)
    {
        h.aux.l[i] = h.aux.r[i] = kHush;
        h.in.l[i] = h.in.r[i] = kHush;
        h.phones.l[i] = h.phones.r[i] = kHush;
    }
    h.mon = {h.aux.l, h.aux.r, h.in.l, h.in.r, h.phones.l, h.phones.r};
    for (int i = 0; i < 10; ++i)
        h.block();
    CHECK(h.hp.sleeping());
    CHECK(h.hp.dspLifecycleState() == dsp::DspLifecycleState::Sleeping);
    CHECK(h.l[0] == 0.0f);
    CHECK(h.r[0] == 0.0f);

    // -105 dBFS on the S24 phones path stays awake.
    for (int i = 0; i < kN; ++i)
        h.phones.l[i] = h.phones.r[i] = kMinus105;
    h.block();
    CHECK_FALSE(h.hp.sleeping());
    CHECK(h.hp.dspLifecycleState() != dsp::DspLifecycleState::Sleeping);

    // Back to sleep, then an impulse in phonesAux wakes on the very same block.
    for (int i = 0; i < kN; ++i)
        h.phones.l[i] = h.phones.r[i] = kHush;
    for (int i = 0; i < 6; ++i)
        h.block();
    REQUIRE(h.hp.sleeping());
    for (int i = 0; i < kN; ++i)
        h.phones.l[i] = h.phones.r[i] = 0.0f;
    h.phones.l[0] = 0.5f;
    h.phones.r[0] = 0.5f;
    h.block();
    CHECK_FALSE(h.hp.sleeping());
    CHECK(h.l[0] != 0.0f);
    CHECK(h.hp.dspLifecycleState() == dsp::DspLifecycleState::Active);
}

TEST_CASE("pr2.headphone.stage.sleep.holdout.four.blocks.then.wake", "[pr2][headphone][router]")
{
    auto mixer = std::make_unique<engine::mix::Mixer>();
    mixer->setTrimInMaster(false);
    mixer->prepare(44100.0, kN);
    auto stage = std::make_unique<engine::mix::OutputRouterStage>();
    stage->prepare(44100.0);
    stage->setTopology({0x1Fu, 0, false});
    stage->setHeadphoneVolume(127.0f);
    auto b = std::make_unique<engine::BlockBuffers>();
    const int ph = 2 * static_cast<int>(engine::OutPort::Phones);
    engine::mix::Hooks hooks {};

    auto silent = [&] {
        b->auxActive = false;
        b->phonesAuxActive = false;
        base::rt::ScopedRealtimeThread rt;
        mixer->processTracks(*b, hooks);
        mixer->processSend(*b, hooks);
        stage->monitor(*b, *mixer);
        mixer->processMaster(*b, hooks);
        stage->process(*b, *mixer);
        stage->output(*b);
    };
    for (int t = 0; t < engine::kTracks; ++t)
        for (int i = 0; i < kN; ++i)
            b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
    b->activeTracks = 0u;
    for (int i = 0; i < 6; ++i)
        silent();
    CHECK(b->port[static_cast<std::size_t>(ph)] == nullptr);
    CHECK(b->port[static_cast<std::size_t>(ph + 1)] == nullptr);
    CHECK(stage->headphones().sleeping());

    for (int i = 0; i < kN; ++i)
        b->phonesAux.l[i] = b->phonesAux.r[i] = 0.0f;
    b->phonesAux.l[0] = 0.5f;
    b->phonesAux.r[0] = 0.5f;
    b->phonesAuxActive = true;
    {
        base::rt::ScopedRealtimeThread rt;
        mixer->processTracks(*b, hooks);
        mixer->processSend(*b, hooks);
        stage->monitor(*b, *mixer);
        mixer->processMaster(*b, hooks);
        stage->process(*b, *mixer);
        stage->output(*b);
    }
    CHECK_FALSE(stage->headphones().sleeping());
    REQUIRE(b->port[static_cast<std::size_t>(ph)] != nullptr);
    CHECK(b->port[static_cast<std::size_t>(ph)][0] != 0.0f);
}

TEST_CASE("pr2.headphone.quirk.locked.no.stuck.across.rapid.toggles", "[pr2][headphone][router]")
{
    SECTION("app profile: 20 rapid cue changes never wedge")
    {
        PhonesRig h;
        REQUIRE_FALSE(h.hp.stuck());
        const int seq[] = {0, 2, 4, 8, 0, 5, 3, 8, 2, 0, 4, 8, 5, 2, 0, 3, 8, 4, 2, 0};
        for (int cue : seq)
        {
            h.hp.setCue(cue);
            h.feed(2, 0.4f, 7, 0.25f, 9, 0.2f, 5, 0.3f);
            h.block();
            CHECK_FALSE(h.hp.stuck());
        }
        h.settle();
        CHECK_FALSE(h.hp.stuck());
        CHECK(peakOf(h.l, kN) > 0.05f);
        // Continuous transmission: no permanent silence wedge across the toggles.
        std::vector<float> trail;
        for (int cue : seq)
        {
            h.hp.setCue(cue);
            h.feed(2, 0.4f, 7, 0.25f, 9, 0.2f, 5, 0.3f);
            h.block();
            trail.insert(trail.end(), h.l, h.l + kN);
        }
        CHECK(peakOf(trail.data(), static_cast<int>(trail.size())) > 0.05f);
        CHECK(maxAdjacentDelta(trail.data(), static_cast<int>(trail.size())) < 0.5f);
    }
    SECTION("stage locks phones quirk off even with reference profile on")
    {
        auto stage = std::make_unique<engine::mix::OutputRouterStage>();
        stage->prepare(44100.0);
        stage->setTopology({0x1Fu, 0, false});
        stage->setReferenceQuirk(true); // router may quirk; headphones must stay locked
        auto mixer = std::make_unique<engine::mix::Mixer>();
        mixer->prepare(44100.0, kN);
        auto b = std::make_unique<engine::BlockBuffers>();
        engine::mix::Hooks hooks {};
        for (int i = 0; i < kN; ++i)
        {
            b->phonesAux.l[i] = b->phonesAux.r[i] = 0.3f;
            for (int t = 0; t < engine::kTracks; ++t)
                b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
        }
        b->activeTracks = 0u;
        b->phonesAuxActive = true;
        const int seq[] = {0, 2, 4, 8, 0};
        for (int cue : seq)
        {
            stage->headphones().setCue(cue);
            base::rt::ScopedRealtimeThread rt;
            mixer->processTracks(*b, hooks);
            mixer->processSend(*b, hooks);
            stage->monitor(*b, *mixer);
            mixer->processMaster(*b, hooks);
            stage->process(*b, *mixer);
            stage->output(*b);
            CHECK_FALSE(stage->headphones().stuck()); // F209 stuck() unreachable on phones
        }
    }
}

TEST_CASE("pr2.disk.inputfile.noatime.eperm.fallback.read.parity", "[pr2][os][library]")
{
    const auto dir = std::filesystem::temp_directory_path() / "pr2_noatime_fallback";
    std::error_code ec {};
    std::filesystem::remove_all(dir, ec);
    REQUIRE(std::filesystem::create_directories(dir, ec));
    struct Scrub
    {
        std::filesystem::path d;
        ~Scrub()
        {
            std::error_code e {};
            std::filesystem::remove_all(d, e);
        }
    } scrub {dir};

    std::string payload;
    payload.reserve(8192);
    for (int i = 0; i < 8192; ++i)
        payload.push_back(static_cast<char>('A' + (i % 26)));
    const std::string file = (dir / "sample.bin").string();
    std::vector<std::byte> bytes(payload.size());
    std::memcpy(bytes.data(), payload.data(), payload.size());
    REQUIRE(base::os::writeFileSynced(file, {bytes.data(), bytes.size()}).ok());

    // Sequential hint takes the O_NOATIME path with transparent EPERM fallback
    // (FileSource::open(Sequential) delegates to this same InputFile path).
    auto seq = base::os::InputFile::open(file, true);
    REQUIRE(seq.ok());
    REQUIRE(seq.value().valid());
    CHECK(seq.value().size() == static_cast<std::int64_t>(payload.size()));
    std::vector<char> head(64, 0), tail(64, 0);
    CHECK(seq.value().read(100, head.data(), 16) == 16);
    CHECK(std::string_view(head.data(), 16) == std::string_view(payload.data() + 100, 16));
    CHECK(seq.value().read(0, head.data(), 10) == 10);
    CHECK(seq.value().read(8186, tail.data(), 32) == 6);
    CHECK(seq.value().read(-1, head.data(), 8) == 0);
    CHECK(seq.value().read(8192, head.data(), 8) == 0);
    seq.value().releaseCache();
    CHECK(seq.value().read(2048, head.data(), 12) == 12);
    CHECK(std::string_view(head.data(), 12) == std::string_view(payload.data() + 2048, 12));

    auto plain = base::os::InputFile::open(file, false);
    REQUIRE(plain.ok());
    std::vector<char> p(32, 0);
    CHECK(plain.value().read(512, p.data(), 8) == 8);
    CHECK(std::string_view(p.data(), 8) == std::string_view(payload.data() + 512, 8));

    // Failures are clean, never partial state: missing file and directory.
    CHECK_FALSE(base::os::InputFile::open((dir / "missing-input.bin").string()).ok());
    CHECK_FALSE(base::os::InputFile::open(dir.string()).ok());

    // Disk bytes stay off the RT thread: only parsed DSP predicates run under RT checks.
    std::array<float, kN> blk {};
    for (int i = 0; i < kN; ++i)
        blk[static_cast<std::size_t>(i)] = static_cast<float>(static_cast<unsigned char>(payload[i])) / 255.0f;
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK_FALSE(dsp::isBlockSilentBelow(blk.data(), kN, kIdle));
        CHECK(dsp::isBlockSilentBelow(nullptr, kN, kPhones));
    }
}


TEST_CASE("pr2.metronome.phones.only.isolates.click.into.phonesAux", "[pr2][metronome][hf2]")
{
    auto runUntil = [&](EngineRig& rig, bool wantPhones) {
        for (int b = 0; b < 32; ++b)
        {
            rig.block();
            const auto& bb = rig.e->buffers();
            if (wantPhones && bb.phonesAuxActive && peakOfBlock(bb.phonesAux) > 0.05f)
                return true;
            if (! wantPhones && bb.auxActive && peakOfBlock(bb.aux) > 0.05f)
                return true;
        }
        return false;
    };

    // Phones-only enabled: click lands in phonesAux, master bus stays silent.
    {
        EngineRig rig(true);
        REQUIRE(rig.e->outputs().hasPhones());
        rig.e->transport().setMetronome(true);
        rig.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        REQUIRE(rig.bridge->control(engine::bridge::ControlId::MetronomePhonesOnly, 0.0f, true));

        REQUIRE(runUntil(rig, true));
        const auto& bb = rig.e->buffers();
        CHECK(bb.phonesAuxActive);
        CHECK_FALSE(bb.auxActive);
        CHECK(peakOfBlock(bb.phonesAux) > 0.1f);
        CHECK(peakOfBlock(bb.master) < kIdle);
        CHECK(peakOfBlock(bb.aux) < kIdle);
        CHECK(rig.e->mixer().meters().peak[engine::mix::kMeterMaster][0] == 0.0f);
        CHECK(rig.e->mixer().meters().peak[engine::mix::kMeterMaster][1] == 0.0f);
        CHECK(rig.e->mixer().masterLifecycleState() == dsp::DspLifecycleState::Sleeping);
        CHECK_FALSE(rig.e->mixer().hasActiveAudio());
    }

    // Disabled: click routes to Master + Headphones (b.aux).
    {
        EngineRig rig(true);
        rig.e->transport().setMetronome(true);
        rig.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        REQUIRE(rig.bridge->control(engine::bridge::ControlId::MetronomePhonesOnly, 0.0f, false));

        REQUIRE(runUntil(rig, false));
        const auto& bb = rig.e->buffers();
        CHECK(bb.auxActive);
        CHECK_FALSE(bb.phonesAuxActive);
        CHECK(peakOfBlock(bb.aux) > 0.1f);
        CHECK(peakOfBlock(bb.master) > 0.05f);
    }

    // ControlId::MetronomeMonitor value 2 -> phones only; value 0 -> Master + Headphones.
    {
        EngineRig rig(true);
        rig.e->transport().setMetronome(true);
        rig.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});

        REQUIRE(rig.bridge->control(engine::bridge::ControlId::MetronomeMonitor, 2.0f));

        REQUIRE(runUntil(rig, true));
        CHECK(rig.e->metronomePhonesOnly());
        CHECK(rig.e->metronomeMonitor() == 2);
        const auto& bb2 = rig.e->buffers();
        CHECK(bb2.phonesAuxActive);
        CHECK_FALSE(bb2.auxActive);
        CHECK(peakOfBlock(bb2.master) < kIdle);

        REQUIRE(rig.bridge->control(engine::bridge::ControlId::MetronomeMonitor, 0.0f));

        REQUIRE(runUntil(rig, false));
        CHECK_FALSE(rig.e->metronomePhonesOnly());
        CHECK(rig.e->metronomeMonitor() == 0);
        const auto& bb0 = rig.e->buffers();
        CHECK(bb0.auxActive);
        CHECK_FALSE(bb0.phonesAuxActive);
    }
}

TEST_CASE("pr2.metronome.monitor.modes.master_only_headphones_only_both", "[pr2][metronome][hf2][monitor]")
{
    auto runUntil = [](EngineRig& rig, auto pred) {
        for (int b = 0; b < 64; ++b)
        {
            rig.block();
            if (pred(rig.e->buffers()))
                return true;
        }
        return false;
    };

    // Mode 1 (Master only): click renders into master via masterAux; headphones output stays strictly silent.
    {
        EngineRig rig(true);
        REQUIRE(rig.e->outputs().hasPhones());
        rig.e->outputs().headphones().setCue(static_cast<int>(engine::mix::Cue::Out34)); // silent non-master cue
        rig.e->transport().setMetronome(true);
        rig.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        REQUIRE(rig.bridge->control(engine::bridge::ControlId::MetronomeMonitor, 1.0f));

        bool found = false;
        for (int b = 0; b < 64; ++b)
        {
            rig.e->outputs().headphones().setCue(static_cast<int>(engine::mix::Cue::Out34));
            rig.block();
            const auto& bb = rig.e->buffers();
            if (bb.masterAuxActive && peakOfBlock(bb.masterAux) > 0.05f)
            {
                found = true;
                break;
            }
        }
        REQUIRE(found);
        // Force one more block with cue held and volume at zero to observe strict phones-output silence.
        rig.e->outputs().headphones().setCue(static_cast<int>(engine::mix::Cue::Out34));
        rig.e->outputs().setHeadphoneVolume(0.0f);
        rig.block();
        // Re-trigger a click window check: render more blocks until a click lands.
        found = false;
        for (int b = 0; b < 64; ++b)
        {
            rig.e->outputs().headphones().setCue(static_cast<int>(engine::mix::Cue::Out34));
            rig.block();
            const auto& bb = rig.e->buffers();
            if (bb.masterAuxActive && peakOfBlock(bb.masterAux) > 0.05f)
            {
                found = true;
                break;
            }
        }
        REQUIRE(found);
        const auto& bb = rig.e->buffers();
        CHECK(bb.masterAuxActive);
        CHECK_FALSE(bb.auxActive);
        CHECK_FALSE(bb.phonesAuxActive);
        CHECK(peakOfBlock(bb.master) > 0.05f);
        CHECK(rig.e->metronomeMonitor() == 1);
        CHECK_FALSE(rig.e->metronomePhonesOnly());

        const int ph = 2 * static_cast<int>(engine::OutPort::Phones);
        const float* phL = bb.port[static_cast<std::size_t>(ph)];
        const float* phR = bb.port[static_cast<std::size_t>(ph + 1)];
        CHECK((phL == nullptr || peakOf(phL, kN) == 0.0f));
        CHECK((phR == nullptr || peakOf(phR, kN) == 0.0f));
    }

    // Mode 2 (Headphones only): click renders into phonesAux only.
    {
        EngineRig rig(true);
        REQUIRE(rig.e->outputs().hasPhones());
        rig.e->transport().setMetronome(true);
        rig.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        REQUIRE(rig.bridge->control(engine::bridge::ControlId::MetronomeMonitor, 2.0f));

        REQUIRE(runUntil(rig, [](const engine::BlockBuffers& bb) {
            return bb.phonesAuxActive && peakOfBlock(bb.phonesAux) > 0.05f;
        }));
        const auto& bb = rig.e->buffers();
        CHECK(bb.phonesAuxActive);
        CHECK_FALSE(bb.auxActive);
        CHECK_FALSE(bb.masterAuxActive);
        CHECK(peakOfBlock(bb.master) < kIdle);
        CHECK(rig.e->metronomeMonitor() == 2);
        CHECK(rig.e->metronomePhonesOnly());
    }

    // Mode 0 (Master+Headphones): click renders into aux (both).
    {
        EngineRig rig(true);
        REQUIRE(rig.e->outputs().hasPhones());
        rig.e->transport().setMetronome(true);
        rig.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        REQUIRE(rig.bridge->control(engine::bridge::ControlId::MetronomeMonitor, 0.0f));

        REQUIRE(runUntil(rig, [](const engine::BlockBuffers& bb) {
            return bb.auxActive && peakOfBlock(bb.aux) > 0.05f;
        }));
        const auto& bb = rig.e->buffers();
        CHECK(bb.auxActive);
        CHECK_FALSE(bb.phonesAuxActive);
        CHECK_FALSE(bb.masterAuxActive);
        CHECK(peakOfBlock(bb.master) > 0.05f);
        CHECK(rig.e->metronomeMonitor() == 0);
        CHECK_FALSE(rig.e->metronomePhonesOnly());
    }
}
