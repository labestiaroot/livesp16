// The SceneImage (engine/scene/SceneImage, plan §4.4): built from a model::Project off the audio thread and installed
// into the engine's per-scene tables; the current scene's single-scene stages (sample playback, envelope, FX) follow
// at once, another scene's at the switch.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::Engine;

namespace
{
std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    return e;
}

void runBlocks(Engine& e, int blocks)
{
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::array<float*, Engine::kOutputs> out {};
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in {l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

model::Project makeProject()
{
    model::Project p {};
    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& sc = p.scenes[static_cast<std::size_t>(s)];
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& tr = sc.tracks[static_cast<std::size_t>(t)];
            tr.volume = 10 + s + t;
            tr.pan = t - 8;
            tr.chokeGroup = (t & 3);
            tr.seq.retriggerCount = 1 + (t & 7);
            tr.seq.offset = t - 4;
            tr.seq.transpose = s;
            tr.ampEnv.attack = 0.5;
            tr.ampEnv.volume = 90 + s;
            tr.playback.pitchCents = 100 * s + t;
            tr.thruBypass = (t & 1) != 0;
            tr.lfo.depth = 20 + t;
        }
        sc.patterns[3].length = 32;
        sc.patterns[3].trackMutes[5] = true;
        sc.patterns[3].trackSolos[2] = true;
    }
    p.scenes[2].bpm = 133.0;
    return p;
}
} // namespace

TEST_CASE("scene.image: built from the model", "[engine][scene]")
{
    auto e = makeEngine();
    const auto p = makeProject();
    const auto im = engine::scene::buildSceneImage(p, 2, e->fx());
    REQUIRE(im->scene == 2);
    CHECK(im->bpm == 0.0f); // Scene::bpm is deprecated metadata; transport uses Project::settings.tempo
    CHECK(im->tracks[4].strip.volume == 16);
    CHECK(im->tracks[4].strip.pan == -4);
    CHECK(im->tracks[4].chokeGroup == 0);
    CHECK(im->tracks[5].chokeGroup == 1);
    CHECK(im->tracks[5].retrig.count == 6);
    CHECK(im->tracks[0].offset24 == -4);
    CHECK(im->tracks[0].transpose == 2);
    CHECK(im->tracks[7].env.attack == 64);
    CHECK(im->tracks[7].env.velocity == 92);
    CHECK(im->tracks[7].playback.pitchCents == 207.0f);
    CHECK(im->tracks[7].thruBypass);
    CHECK(im->tracks[7].lfo.depth == 27);
    CHECK(im->patternLength[3] == 32);
    CHECK(im->patternMute[3] == (1u << 5));
    CHECK(im->patternSolo[3] == (1u << 2));
    CHECK(engine::scene::buildSceneImage(p, 0, e->fx())->bpm == 0.0f);
}

TEST_CASE("scene.image: install fills the per-scene tables", "[engine][scene]")
{
    auto e = makeEngine();
    const auto p = makeProject();
    const auto im = engine::scene::buildSceneImage(p, 2, e->fx());
    const auto before0 = e->sources().envelopes().params(7);
    {
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im);
    }
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& tr = im->tracks[static_cast<std::size_t>(t)];
        CHECK(e->mixer().strip(2, t) == tr.strip);
        CHECK(e->router().settings(2, t).chokeGroup == tr.chokeGroup);
        CHECK(e->router().settings(2, t).transpose == tr.transpose);
        CHECK(e->lfos().params(2, t) == tr.lfo);
        CHECK(e->perf().trackRetrig(2, t).count == tr.retrig.count);
        CHECK(e->playback(2, t).pitchCents == tr.playback.pitchCents);
        CHECK(e->envelope(2, t) == tr.env);
    }
    CHECK(e->switcher().patternLength(2, 3) == 32);
    CHECK(e->switcher().patternMute(2, 3) == (1u << 5));
    CHECK(e->switcher().patternSolo(2, 3) == (1u << 2));
    CHECK(e->switcher().sceneBpm(2) == 0.0f);
    // Scene 2 is not current: the single-scene stages keep scene 1's values.
    CHECK(e->sources().envelopes().params(7) == before0);
    // Scene 1 untouched.
    CHECK(e->switcher().patternLength(0, 3) != 32);
}

TEST_CASE("scene.image: the current scene follows at once, another at the switch", "[engine][scene]")
{
    auto e = makeEngine();
    const auto p = makeProject();
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto im = engine::scene::buildSceneImage(p, s, e->fx());
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im);
    }
    REQUIRE(e->currentScene() == 0);
    CHECK(e->envelope(0, 7).velocity == 90);
    CHECK(e->voicePool().envParams(0, 7) == e->envelope(0, 7));
    CHECK(e->envelope(3, 7).velocity == 93);
    CHECK(e->voicePool().envParams(3, 7) == e->envelope(3, 7));
    CHECK(e->outputs().thruBypassMask() == 0xAAAA);

    e->switcher().request(3, 0);
    runBlocks(*e, 4);
    REQUIRE(e->currentScene() == 3);
    // Non-destructive Multi-Rack focus update: Rack 0 and Rack 3 preserve distinct 2D envelopes simultaneously.
    CHECK(e->envelope(0, 7).velocity == 90);
    CHECK(e->voicePool().envParams(0, 7) == e->envelope(0, 7));
    CHECK(e->envelope(3, 7).velocity == 93);
    CHECK(e->voicePool().envParams(3, 7) == e->envelope(3, 7));
    CHECK(e->outputs().scene() == 3);

    // Live per-rack envelope edits reflect immediately on both Rack 3 and Rack 1 without interfering.
    auto env = e->envelope(3, 4);
    env.velocity = 11;
    e->setEnvelope(3, 4, env);
    CHECK(e->envelope(3, 4).velocity == 11);
    CHECK(e->voicePool().envParams(3, 4).velocity == 11);
    env.velocity = 12;
    e->setEnvelope(1, 4, env);
    CHECK(e->envelope(1, 4).velocity == 12);
    CHECK(e->voicePool().envParams(1, 4).velocity == 12);
    CHECK(e->envelope(3, 4).velocity == 11);
    CHECK(e->voicePool().envParams(3, 4).velocity == 11);
    e->switcher().request(1, 0);
    runBlocks(*e, 4);
    REQUIRE(e->currentScene() == 1);
    CHECK(e->envelope(1, 4).velocity == 12);
    CHECK(e->voicePool().envParams(1, 4).velocity == 12);
    CHECK(e->envelope(3, 4).velocity == 11);
    CHECK(e->voicePool().envParams(3, 4).velocity == 11);
}
