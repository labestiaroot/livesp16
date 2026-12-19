// PR-C0a (UI-P1-02): OutputRouterStage publishes the headphone/cue stereo peak and clip independently of the
// master bus, so the OUTPUT screen's HP meter shows a real signal.
#include "RoutingTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/BlockBuffers.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/OutputRouterStage.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace
{
constexpr int kN = engine::kBlockFrames;

// Steps 8b-13 the way the engine runs them, with a phones/cue aux bus the test fills.
struct PhonesRig
{
    std::unique_ptr<engine::mix::Mixer> mixer = std::make_unique<engine::mix::Mixer>();
    std::unique_ptr<engine::mix::OutputRouterStage> stage = std::make_unique<engine::mix::OutputRouterStage>();
    std::unique_ptr<engine::BlockBuffers> b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks {};

    PhonesRig()
    {
        mixer->setTrimInMaster(false);
        mixer->prepare(44100.0, kN);
        stage->prepare(44100.0);
        stage->setTopology({0x1Fu, 0, false}); // Main, OUT 3-4 ... 7-8, Phones
        stage->setHeadphoneVolume(127.0f);
        b->activeTracks = 0;
        b->auxActive = false;
        b->phonesAuxActive = true;
        for (int t = 0; t < engine::kTracks; ++t)
            for (int i = 0; i < kN; ++i)
                b->track[static_cast<std::size_t>(t)].l[i] = b->track[static_cast<std::size_t>(t)].r[i] = 0.0f;
    }
    void setPhones(float l, float r)
    {
        for (int i = 0; i < kN; ++i)
        {
            b->phonesAux.l[i] = l;
            b->phonesAux.r[i] = r;
        }
    }
    void block()
    {
        base::rt::ScopedRealtimeThread rt;
        mixer->processTracks(*b, hooks);
        mixer->processSend(*b, hooks);
        stage->monitor(*b, *mixer);
        mixer->processMaster(*b, hooks);
        stage->process(*b, *mixer);
        stage->output(*b);
    }
    const engine::mix::MeterBlock& meters() const { return mixer->meters(); }
};
} // namespace

TEST_CASE("PR-C0a: OutputRouterStage phones peak reports L/R independent of the master bus",
          "[engine][pr-c0a][output][router]")
{
    PhonesRig r;
    const int master = engine::kTracks + 2; // MeterBlock: 16 tracks, send A, send B, master

    // Cue/headphone signal only: no tracks, no master, different L/R.
    r.setPhones(0.5f, 0.25f);
    r.block();
    CHECK(r.stage->phonesPeak()[0] > 0.0f);
    CHECK(r.stage->phonesPeak()[1] > 0.0f);
    CHECK(r.stage->phonesPeak()[0] > r.stage->phonesPeak()[1]); // the two channels are metered separately
    CHECK_FALSE(r.stage->phonesClip());
    CHECK(r.meters().peak[master][0] == 0.0f); // the master bus is silent ...
    CHECK(r.meters().peak[master][1] == 0.0f);

    // A master-only signal is audible in the headphones (they monitor the master plus the cue), but the
    // headphone peak is metered on its own post-cue/monitor path: with the cue silent it follows the master.
    r.setPhones(0.0f, 0.0f);
    r.b->phonesAuxActive = false;
    r.b->activeTracks = 1u;
    for (int i = 0; i < kN; ++i)
    {
        r.b->track[0].l[i] = 0.4f;
        r.b->track[0].r[i] = 0.2f;
    }
    r.block();
    CHECK(r.meters().peak[master][0] > 0.0f);
    CHECK(r.stage->phonesPeak()[0] > 0.0f);
    CHECK(r.stage->phonesPeak()[0] > r.stage->phonesPeak()[1]); // still per channel

    // A hot headphone signal latches clip.
    for (int i = 0; i < kN; ++i)
    {
        r.b->track[0].l[i] = r.b->track[0].r[i] = 0.0f;
    }
    r.b->activeTracks = 0u;
    r.b->phonesAuxActive = true;
    r.setPhones(8.0f, 8.0f);
    r.block();
    CHECK(r.stage->phonesPeak()[0] >= 1.0f);
    CHECK(r.stage->phonesClip());
}

// The full engine: a phones-only BROWSE preview (ADR-DSP-LIFECYCLE §5.1) with unity preview gain and unity
// headphone volume renders into the phones path, and the published UiFeed carries its stereo peak (and clip)
// while the master bus stays silent — the feed the OUTPUT screen's HP meter draws (Engine::accumulateFeed).
TEST_CASE("PR-C0a: Engine publishes UiFeed.headphonePeak from the phones-only cue while master stays silent",
          "[engine][pr-c0a][output][feed]")
{
    constexpr int kN = engine::kBlockFrames;
    constexpr double kPi = 3.14159265358979323846;

    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg;
    cfg.topology.outputs = 0x1Fu; // Main, OUT 3-4 ... 7-8, Phones
    cfg.topology.inputs = 0;
    e->prepare(cfg);
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    REQUIRE(e->outputs().hasPhones());

    // Unity phones gain and unity preview gain: the metered phones peak tracks the rendered amplitudes.
    REQUIRE(bridge->setParam(params::ParamId::ProjectHeadphoneVolume, base::Scope::project(), 127.0f));
    REQUIRE(bridge->control(engine::bridge::ControlId::PreviewGain, 1.0f));
    REQUIRE(bridge->control(engine::bridge::ControlId::PreviewPhonesOnly, 0.0f, true));

    // One device period = one 64-frame engine block; process() publishes the feed at its end.
    std::vector<std::vector<float>> bufs(static_cast<std::size_t>(engine::Engine::kOutputs),
                                         std::vector<float>(static_cast<std::size_t>(kN), 0.0f));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    const auto step = [&](int blocks) {
        for (int i = 0; i < blocks; ++i)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = kN;
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        return e->uiFeed();
    };

    // Silence settles: no headphone peak, no clip, master silent.
    auto f = step(8);
    CHECK(f.headphonePeak[0] == 0.0f);
    CHECK(f.headphonePeak[1] == 0.0f);
    CHECK_FALSE(f.headphoneClip);
    CHECK(f.peak[engine::mix::kMeterMaster][0] == 0.0f);
    CHECK(f.peak[engine::mix::kMeterMaster][1] == 0.0f);

    // A stereo preview tone, L louder than R, isolated to the phones path.
    auto* buf = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    REQUIRE(buf != nullptr);
    {
        float* l = dsp::writableChannel(buf, 0);
        float* r = dsp::writableChannel(buf, 1);
        REQUIRE(l != nullptr);
        REQUIRE(r != nullptr);
        for (std::int64_t i = 0; i < 44100; ++i)
        {
            const float s = static_cast<float>(std::sin(2.0 * 440.0 * kPi * static_cast<double>(i) / 44100.0));
            l[i] = 0.5f * s;
            r[i] = 0.25f * s;
        }
    }
    REQUIRE(bridge->installPreview(buf));
    f = step(8);
    CHECK(f.headphonePeak[0] > 0.05f);
    CHECK(f.headphonePeak[1] > 0.02f);
    CHECK(f.headphonePeak[0] > f.headphonePeak[1]); // per channel, not one mono value
    CHECK(f.peak[engine::mix::kMeterMaster][0] == 0.0f); // phones-only: the master bus stays silent
    CHECK(f.peak[engine::mix::kMeterMaster][1] == 0.0f);
    CHECK_FALSE(f.headphoneClip);

    // A hot phones-only signal latches the feed's clip bit, still independent of master.
    REQUIRE(bridge->installPreview(nullptr));
    for (int b = 0; b < 8 && e->preview().active(); ++b)
        step(1);
    CHECK_FALSE(e->preview().active());
    auto* hot = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    REQUIRE(hot != nullptr);
    for (int c = 0; c < 2; ++c)
    {
        float* ch = dsp::writableChannel(hot, c);
        REQUIRE(ch != nullptr);
        for (std::int64_t i = 0; i < 44100; ++i)
            ch[i] = 8.0f * static_cast<float>(std::sin(2.0 * 440.0 * kPi * static_cast<double>(i) / 44100.0));
    }
    REQUIRE(bridge->installPreview(hot));
    f = step(8);
    CHECK(f.headphonePeak[0] >= 1.0f);
    CHECK(f.headphonePeak[1] >= 1.0f);
    CHECK(f.headphoneClip);
    CHECK(f.peak[engine::mix::kMeterMaster][0] == 0.0f);
    CHECK(f.peak[engine::mix::kMeterMaster][1] == 0.0f);

    // Teardown: stop the preview, let the engine retire the buffers, then free them here.
    REQUIRE(bridge->installPreview(nullptr));
    for (int b = 0; b < 8 && e->preview().active(); ++b)
        step(1);
    CHECK_FALSE(e->preview().active());
    bridge->collect();
    CHECK(buf->refs.load() == 0);
    CHECK(hot->refs.load() == 0);
    bridge.reset(); // the bridge goes before the engine it drives
    dsp::freeSampleBuffer(buf);
    dsp::freeSampleBuffer(hot);
}
