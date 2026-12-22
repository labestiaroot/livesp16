// domain::render: the offline render on a private engine — a pattern's length × repeats at the scene tempo, a stem
// with only its track audible, the arrangement until the song stops, the REMAINDER modes, the WAV encoding and the
// file names; the same job twice gives the same samples.
#include "domain/Render.h"

#include "domain/EngineSync.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace domain::render;
namespace fs = std::filesystem;

namespace
{
// A burst of `frames` at 0.5 (mono).
struct Burst
{
    explicit Burst(std::int64_t frames)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[i] = 0.5f;
    }
    ~Burst() { dsp::freeSampleBuffer(buffer); }
    dsp::SampleBuffer* buffer = nullptr;
};

std::unique_ptr<model::Project> project()
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    for (int s = 0; s < 16; s += 4)
        pat.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    return p;
}

Rendered run(const model::Project& p, const Job& job, const Burst& b)
{
    OfflineRender r(p, job, [&](int s, int t) { return s == 0 && t == 0 ? b.buffer : nullptr; });
    int guard = 0;
    while (r.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(r.done());
    return r.take();
}

float peak(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0;
    for (std::size_t i = from; i < std::min(to, v.size()); ++i)
        m = std::max(m, std::fabs(v[i]));
    return m;
}
} // namespace

TEST_CASE("render: a pattern for its length × repeats, deterministic")
{
    Burst b(2000);
    auto p = project();
    Job job;
    job.repeats = 2;
    const auto r = run(*p, job, b);
    CHECK(r.nominalFrames == 2 * 88200); // 2 × 16 steps at 120 BPM
    CHECK(r.left.size() == static_cast<std::size_t>(r.nominalFrames));
    CHECK(r.sixteenths == 32);
    CHECK(r.bpm == Catch::Approx(120.0));
    CHECK(peak(r.left, 0, 3000) > 0.05f);      // step 1
    CHECK(peak(r.left, 6000, 21000) < 1e-4f);  // between the hits
    CHECK(peak(r.left, 22050, 25000) > 0.05f); // step 5
    CHECK(peak(r.left, 88200, 91000) > 0.05f); // the second pass
    const auto again = run(*p, job, b);
    CHECK(again.left == r.left);

    p->scenes[0].bpm = 60.0; // deprecated per-scene metadata ignored by transport
    job.repeats = 1;
    CHECK(run(*p, job, b).nominalFrames == 88200);

    p->settings.tempo = 60.0; // global project tempo controls transport
    CHECK(run(*p, job, b).nominalFrames == 2 * 88200);
}

TEST_CASE("render: a stem hears only its track")
{
    Burst b(2000);
    auto p = project();
    p->scenes[0].tracks[0].mute = true; // a muted track still renders as its stem
    Job job;
    job.source = Source::Track;
    job.track = 0;
    CHECK(peak(run(*p, job, b).left, 0, 3000) > 0.05f);
    job.track = 1;
    CHECK(peak(run(*p, job, b).left, 0, 88200) < 1e-6f);
}

TEST_CASE("render: the arrangement until the song stops")
{
    Burst b(2000);
    auto p = project();
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    p->arrangement.sections.push_back({0, 0, 2, {}, {}});
    Job job;
    job.source = Source::Arrangement;
    const auto r = run(*p, job, b);
    CHECK(r.sixteenths == 48);
    CHECK(std::llabs(r.nominalFrames - 3 * 88200) <= 2 * 64); // block-exact
    CHECK(peak(r.left, 2 * 88200, 2 * 88200 + 3000) > 0.05f); // row 2, pass 2
}

TEST_CASE("render: REMAINDER CUT / LEAVE / WRAP")
{
    Burst b(20000); // longer than a step: the last hit rings past the end
    auto p = project();
    p->scenes[0].patterns[0].cells[0][15].trig = model::Trig::Full;
    Job job;
    const auto cut = run(*p, job, b);
    job.remainder = Remainder::Leave;
    const auto leave = run(*p, job, b);
    CHECK(leave.nominalFrames == 88200);
    CHECK(leave.left.size() > cut.left.size() + 5000);
    CHECK(leave.left.size() < cut.left.size() + 44100);
    job.remainder = Remainder::Wrap;
    const auto wrap = run(*p, job, b);
    CHECK(wrap.left.size() == cut.left.size());
    CHECK(peak(wrap.left, 3000, 5000) > peak(cut.left, 3000, 5000) + 0.05f); // the tail lands on the start
}

TEST_CASE("render: WAV encoding and file names")
{
    Rendered r;
    r.left = {0.5f, -0.25f};
    r.right = {0.0f, 1.0f};
    double peakDb = 0;
    auto wav = encodeWav(r, 16, false, peakDb);
    REQUIRE(wav.size() == 44 + 2 * 2 * 2);
    CHECK(std::memcmp(wav.data(), "RIFF", 4) == 0);
    CHECK(std::memcmp(wav.data() + 8, "WAVE", 4) == 0);
    const auto s16 = [&](std::size_t at)
    { return static_cast<std::int16_t>(static_cast<unsigned>(wav[at]) | static_cast<unsigned>(wav[at + 1]) << 8); };
    CHECK(s16(44) == 16384); // 0.5
    CHECK(s16(46) == 0);
    CHECK(s16(50) == 32767); // 1.0
    CHECK(peakDb == Catch::Approx(0.0).margin(1e-6));
    CHECK(encodeWav(r, 24, false, peakDb).size() == 44 + 2 * 2 * 3);
    CHECK(encodeWav(r, 32, false, peakDb).size() == 44 + 2 * 2 * 4);
    encodeWav(r, 24, true, peakDb);
    CHECK(peakDb == Catch::Approx(-1.0).margin(1e-6));

    const auto dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "render-files";
    fs::remove_all(dir);
    Job job;
    job.scene = 1;
    job.pattern = 2;
    const auto f = fileFor(dir, "My Song", job);
    CHECK(f.filename() == "My Song_02_03_1.wav");
    REQUIRE(writeWav(f, r, 16, false, peakDb));
    CHECK(fs::file_size(f) == 52);
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_02_03_2.wav");
    job.source = Source::Arrangement;
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_ARR_1.wav");
    job.source = Source::Track;
    job.track = 4;
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_02_03_T05_1.wav");
}

TEST_CASE("render: TO TRACK puts the files on the free SAMPLE tracks, one undo step")
{
    auto p = model::newProject();
    p->samples.push_back(model::SampleRef{"sha256:kick", "$Lib/Samples/kick.wav", "kick", {}});
    p->scenes[1].tracks[0].playback.sample = "sha256:kick";
    p->scenes[1].tracks[1].type = model::TrackType::Midi;
    edit::CommandBus bus(std::move(p));
    const auto original = bus.project();

    const auto free = freeTracks(bus.project(), 1);
    REQUIRE(free.size() == static_cast<std::size_t>(base::kTracks - 2));
    CHECK(free.front() == 2);
    CHECK(freeTracks(bus.project(), -1).empty());

    const std::vector<model::SampleRef> refs{
        {"sha256:mix", "$Lib/RenderedAudio/a_1.wav", "a_1", {}},
        {"sha256:kick", "$Lib/RenderedAudio/a_T01_1.wav", "a_T01_1", {}}, // the same bytes as a pool sample
    };
    CHECK_FALSE(placeOnTracks(bus.project(), 1, {}));
    auto cmd = placeOnTracks(bus.project(), 1, refs);
    REQUIRE(cmd);
    bus.execute(std::move(cmd));
    const auto& sc = bus.project().scenes[1];
    CHECK(sc.tracks[2].playback.sample == "sha256:mix");
    CHECK(sc.tracks[3].playback.sample == "sha256:kick");
    CHECK(bus.project().samples.size() == 2); // the known id is reused
    REQUIRE(bus.project().sample("sha256:mix") != nullptr);
    CHECK(bus.project().sample("sha256:mix")->path == "$Lib/RenderedAudio/a_1.wav");
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Not enough free tracks: refused.
    std::vector<model::SampleRef> many(free.size() + 1, refs[0]);
    CHECK_FALSE(placeOnTracks(bus.project(), 1, many));
}

TEST_CASE("render: BUG-03 Track stem is bit-isolated from Send B and RackBus FX across scenes",
          "[domain][render][bug-03]")
{
    Burst b(2000);
    auto pFx = project();
    pFx->scenes[0].tracks[0].send.amount = 127;
    pFx->scenes[0].tracks[0].send.amountB = 127;

    // Audible distorting FX in Send A, Send B, and every scene's RackBus with max bus sends.
    auto& sA = pFx->sendChainSlot(0);
    sA.type = model::EffectType::SendDelay;
    sA.params = {0.2, 0.7, 0.8, 0.1, 0.5, 1.0};
    auto& sB = pFx->sendBChainSlot(0);
    sB.type = model::EffectType::Saturator;
    sB.params = {0.95, 0.5, 0.5, 0.5, 0.0, 1.0};
    for (int sc = 0; sc < base::kScenes; ++sc)
    {
        auto& bus = pFx->scenes[static_cast<std::size_t>(sc)].bus;
        bus.sendA = 127;
        bus.sendB = 127;
        auto& rbFx = bus.chainSlot(0);
        rbFx.type = model::EffectType::Distortion;
        rbFx.params = {0.95, 0.2, 0.8, 0.5, 0.5, 1.0};
    }

    auto pClean = project();
    pClean->scenes[0].tracks[0].send.amount = 0;
    pClean->scenes[0].tracks[0].send.amountB = 0;

    // Confirm Send B + RackBus FX are genuinely audible in a Pattern mix render.
    Job patJob;
    patJob.source = Source::Pattern;
    patJob.repeats = 1;
    const auto patFx = run(*pFx, patJob, b);
    const auto patClean = run(*pClean, patJob, b);
    float patDiff = 0.0f;
    for (std::size_t i = 0; i < std::min(patFx.left.size(), patClean.left.size()); ++i)
        patDiff = std::max(patDiff, std::fabs(patFx.left[i] - patClean.left[i]));
    REQUIRE(patDiff > 0.01f);

    // Track stem must match the manually cleared project within <= 1e-6f (zero Send B / RackBus bleed).
    Job stemJob;
    stemJob.source = Source::Track;
    stemJob.track = 0;
    stemJob.repeats = 1;
    // Verify prepareProject() directly clears Send A/B amounts, global Send A/B chains, and all RackBus sends/FX (M3a).
    const auto prep = domain::render::prepareProject(*pFx, stemJob);
    REQUIRE(prep != nullptr);
    CHECK(prep->scenes[0].tracks[0].send.amount == 0);
    CHECK(prep->scenes[0].tracks[0].send.amountB == 0);
    CHECK(prep->scenes[0].tracks[0].output == model::OutputAssign::Master);
    CHECK(prep->sendChainSlot(0).type == model::EffectType::Off);
    CHECK(prep->sendBChainSlot(0).type == model::EffectType::Off);
    for (int sc = 0; sc < base::kScenes; ++sc)
    {
        const auto& bus = prep->scenes[static_cast<std::size_t>(sc)].bus;
        CHECK(bus.sendA == 0);
        CHECK(bus.sendB == 0);
        CHECK(bus.chainSlot(0).type == model::EffectType::Off);
    }

    const auto stemFx = run(*pFx, stemJob, b);
    const auto stemClean = run(*pClean, stemJob, b);
    REQUIRE(stemFx.left.size() == stemClean.left.size());
    REQUIRE(stemFx.right.size() == stemClean.right.size());
    float maxDiff = 0.0f;
    for (std::size_t i = 0; i < stemFx.left.size(); ++i)
    {
        maxDiff = std::max(maxDiff, std::fabs(stemFx.left[i] - stemClean.left[i]));
        maxDiff = std::max(maxDiff, std::fabs(stemFx.right[i] - stemClean.right[i]));
    }
    CHECK(maxDiff <= 1e-6f);
}

TEST_CASE("render: BUG-04 OfflineRender clears unused scenes so 64-chain pool does not exhaust scene 15",
          "[domain][render][bug-04]")
{
    Burst b(2000);
    auto p = model::newProject();
    p->settings.tempo = 120.0;

    // Populate scenes 0..14 with 15 * 6 = 90 Track FX chains (> 64-chain physical pool limit).
    for (int sc = 0; sc < 15; ++sc)
        for (int t = 0; t < 6; ++t)
            p->scenes[static_cast<std::size_t>(sc)].tracks[static_cast<std::size_t>(t)].insertFx[0].type =
                model::EffectType::Chorus;

    // Put an audible Distortion on target scene 15 track 0 + trig on step 0.
    auto& sc15 = p->scenes[15];
    sc15.patterns[0].length = 16;
    sc15.patterns[0].cells[0][0].trig = model::Trig::Full;
    sc15.tracks[0].insertFx[0].type = model::EffectType::Distortion;
    sc15.tracks[0].insertFx[0].params = {0.95, 0.2, 0.8, 0.5, 0.5, 1.0};

    const auto lookup15 = [&](int s, int t) -> const dsp::SampleBuffer*
    { return (s == 15 && t == 0) ? b.buffer : nullptr; };
    Job job;
    job.source = Source::Pattern;
    job.scene = 15;
    job.pattern = 0;
    job.repeats = 1;

    OfflineRender wetRender(*p, job, lookup15);
    int guard = 0;
    while (wetRender.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(wetRender.done());
    const auto wet = wetRender.take();

    // Contrast against dry render with scene 15 track 0 FX disabled.
    p->scenes[15].tracks[0].insertFx[0] = {};
    OfflineRender dryRender(*p, job, lookup15);
    guard = 0;
    while (dryRender.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(dryRender.done());
    const auto dry = dryRender.take();

    REQUIRE(wet.left.size() == dry.left.size());
    float maxDiff = 0.0f;
    for (std::size_t i = 0; i < wet.left.size(); ++i)
        maxDiff = std::max(maxDiff, std::fabs(wet.left[i] - dry.left[i]));
    CHECK(maxDiff > 0.05f);
}

TEST_CASE("render: BUG-04 dense 16-scene Arrangement drains EngineBridge incrementally without SPSC overflow",
          "[domain][render][bug-04]")
{
    Burst b(2000);
    auto p = model::newProject();
    p->settings.tempo = 120.0;

    // Populate all 16 scenes with patterns, steps, motion lanes, tracks, and FX to stress installProject().
    for (int sc = 0; sc < base::kScenes; ++sc)
    {
        auto& scene = p->scenes[static_cast<std::size_t>(sc)];
        for (int patIdx = 0; patIdx < base::kPatterns; ++patIdx)
        {
            auto& pat = scene.patterns[static_cast<std::size_t>(patIdx)];
            pat.length = 16;
            for (int t = 0; t < base::kTracks; ++t)
                for (int step = 0; step < 16; step += 4)
                    pat.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        }
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& tr = scene.tracks[static_cast<std::size_t>(t)];
            for (int u = 0; u < model::Track::chainSlotCount(); ++u)
                tr.chainSlot(u).type = model::EffectType::Chorus;
            tr.motion.push_back(model::MotionLane{"track.volume", 0, {{0.0, 100.0}, {8.0, 95.0}}, {}});
        }
        for (int u = 0; u < model::RackBus::chainSlotCount(); ++u)
            scene.bus.chainSlot(u).type = model::EffectType::Chorus;
        p->arrangement.sections.push_back({static_cast<std::uint8_t>(sc),
                                           static_cast<std::uint8_t>(sc),
                                           1,
                                           {},
                                           static_cast<std::uint16_t>(1u << sc)});
    }
    for (int u = 0; u < p->sendChainCount(); ++u)
        p->sendChainSlot(u).type = model::EffectType::Chorus;
    for (int u = 0; u < p->sendBChainCount(); ++u)
        p->sendBChainSlot(u).type = model::EffectType::Chorus;
    for (int u = 0; u < p->masterChainCount(); ++u)
        p->masterChainSlot(u).type = model::EffectType::Chorus;

    // Verify incremental EngineSync::installProject drains cleanly with zero dropped messages past kMsgCapacity (4096).
    {
        engine::Engine eng;
        engine::EngineConfig cfg;
        cfg.fxInstances = ::fx::Instances::OnDemand;
        eng.prepare(cfg);
        engine::bridge::EngineBridge bridge(eng);
        domain::EngineSync sync(bridge, eng.fx());
        // Pre-seed 2600 param messages (simulating concurrent setup / hostPlugins traffic) so total setup > 4096.
        for (int i = 0; i < 2600; ++i)
            REQUIRE(bridge.setParam(params::ParamId::ProjectTempo, base::Scope::project(), 120.0f));
        sync.setSampleHook([&](const model::Project&, int s, int t)
                           { bridge.installSample(s, t, (s == 15 && t == 0) ? b.buffer : nullptr); });
        int batches = 0;
        sync.installProject(*p,
                            [&]()
                            {
                                ++batches;
                                while (bridge.queuedApprox() > 0)
                                {
                                    bridge.drain(eng);
                                    bridge.collect();
                                }
                            });
        while (bridge.queuedApprox() > 0)
        {
            bridge.drain(eng);
            bridge.collect();
        }
        CHECK(batches >= base::kScenes);
        CHECK(bridge.dropped() == 0);
        CHECK(bridge.applied() > engine::bridge::EngineBridge::kMsgCapacity);
    }

    // Now execute full OfflineRender Arrangement and verify late scene 15 pattern 15 plays cleanly.
    const auto lookupLate = [&](int s, int t) -> const dsp::SampleBuffer*
    { return (s == 15 && t == 0) ? b.buffer : nullptr; };
    Job job;
    job.source = Source::Arrangement;
    OfflineRender arrRender(*p, job, lookupLate);
    CHECK(arrRender.setupDrainCount() >= static_cast<std::size_t>(base::kScenes));
    CHECK(arrRender.peakSetupQueued() > 0u);
    CHECK(arrRender.peakSetupQueued() < 512u);
    int guard = 0;
    while (arrRender.step(256) && ++guard < 200000)
    {
    }
    REQUIRE(arrRender.done());
    const auto out = arrRender.take();
    CHECK(out.sixteenths == 16 * 16);
    CHECK(peak(out.left, 0, 14 * 88200) < 1e-6f);
    const std::size_t scene15Start = 15u * 88200u;
    CHECK(peak(out.left, scene15Start, scene15Start + 3000) > 0.05f);
    CHECK(peak(out.left, scene15Start + 44100, scene15Start + 47100) > 0.05f);
}

TEST_CASE("render: BUG-04 hostPlugins deduplicates RackBus, Send A, and Master across multi-scene Arrangement",
          "[domain][render][bug-04]")
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;

    // 4-scene Arrangement (scenes 0..3 active; RackBus 7 intentionally inactive).
    for (int sc = 0; sc < 4; ++sc)
        p->arrangement.sections.push_back({static_cast<std::uint8_t>(sc), 0, 1, {}, {}});

    const auto setMissing = [](model::EffectSlot& slot, std::string id)
    {
        slot.type = model::EffectType::Plugin;
        slot.params[5] = 1.0;
        slot.plugin.id = std::move(id);
    };
    setMissing(p->scenes[0].bus.chainSlot(0), "missing.rack0.clap");
    setMissing(p->scenes[7].bus.chainSlot(0), "missing.rack7.clap");
    setMissing(p->sendChainSlot(0), "missing.sendA.clap");
    setMissing(p->masterChainSlot(0), "missing.master.clap");

    Job job;
    job.source = Source::Arrangement;
    OfflineRender r(*p, job, {});
    int guard = 0;
    while (r.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(r.done());
    const auto out = r.take();

    const auto countMissing = [&](std::string_view needle)
    {
        int n = 0;
        for (const auto& m : out.missing)
            if (m.find(needle) != std::string::npos)
                ++n;
        return n;
    };
    CHECK(out.missing.size() == 3);
    CHECK(countMissing("missing.rack0.clap") == 1);
    CHECK(countMissing("missing.sendA.clap") == 1);
    CHECK(countMissing("missing.master.clap") == 1);
    CHECK(countMissing("missing.rack7.clap") == 0);
}
